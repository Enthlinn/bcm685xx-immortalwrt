# M8 硬件加速：主线 bcm_sf2/CFP 与 6856 开源 xrdp 对照调研（可操作建议）

- 日期：2027-01-01
- 范围：只读调研（不上板、不改代码、不构建）。对象：M8 自研 6.18 驱动 `port/xrdp/`（BGW320-505，BCM6858/BCM96858）＋既有板测基线，对照：
  - 主线 4709/4908：`linux-6.18.69/drivers/net/dsa/bcm_sf2.c`、`bcm_sf2_cfp.c`、`bcm_sf2.h`、`bcm_sf2_regs.h`（亦见 `docs/reference/mainline-port-refs/mainline/drivers/net/dsa/`）；同目录 `bcm4908_enet.c`、`bcmsysport.c`。
  - 6856 开源：`vendor/ref/crysister-bcm685xx/bcm6856_xrdp/`（6.18 纯源码 netdev 驱动）、`vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/`（用户态 + `kmod/bcm6856_natc.ko` + Core0/1..7 微码源码）、`vendor/crysister/bcm685xx-immortalwrt/target/linux/bcmbca/files-6.18/include/linux/bcm6856_xrdp_offload.h`。
- 结论性质：静态代码证据；凡标「U」者未验证，须在实施前实验确认。

---

## 0. 结论摘要

1. **主线 bcm_sf2（4709/4908）不是"TC flow offload"范例**。它走 DSA + b53 公共库（`bcm_sf2.c:1231-1271`），**没有任何 `ndo_setup_tc`/`flow_block_cb`/TC flower**；`bcm4908_enet.c`/`bcmsysport.c` 亦无 `setup_tc`。它的 CFP TCAM 通过 **ethtool `get_rxnfc`/`set_rxnfc`**（`bcm_sf2.c:1264-1265`，`bcm_sf2_cfp.c:1104-1190`）接入，动作**只有"改 ARL 目标为指定 port+queue"**（`bcm_sf2_cfp.c:212-260`、`:846-862`），**不支持 drop/trap/改写**；L2 转发、FDB、VLAN、STP 全部下沉到 b53（`bcm_sf2.c:1252-1267`），CPU 口是 DSA/IMP 口 + Broadcom tag（`bcm_sf2.c:185,301`，`:1232`）。
2. **6856 开源 xrdp 才是"自研微码 + 主机下发规则"的可操作模板**：
   - `bcm6856_xrdp_main.c` 只做 netdev × 4 + BBH host ring（TX/RX）+ IRQ/NAPI + 固件加载 + `ndo_setup_tc` 转发（`:1802-1834`）；**不自己写任何 NATC/TCAM/ARL 表**，全部交给 `bcm6856_natc.ko` 注册的 `bcm6856_rnr_offload_ops`（`bcm6856_natc.c:2353-2356`、`:6699`）。
   - `bcm6856_natc.ko` 实现标准 **`TC_SETUP_FT`（flow_block_cb 绑定，`:1838-1966`）+ `FLOW_CLS_REPLACE/DESTROY/STATS`**（`:1362-1834`），把 nft flowtable（或 tc flower）规则翻译成 NATC 表项；结果字段布局是 6856 自己的 `res.data[8..31]`（`:1630-1718`）。
   - **数据面完全在 Core0 微码 `rnr_natc_fastpath.S`**：它自己读 NATC 结果、做 TTL/NAT/MAC/encap 改写并从 BBH_TX 发帧（不经过 stock runner 的 dispatcher/fw4）；L2 FDB 由 HASH 引擎（2112 项）+ Core4 微码 `hash_l2_fdb` 管理（`rnr_worker.S`），**不接 Linux bridge FDB offload，也没有 ARL**。
3. **对 M8**：
   - 6856 的 TC 接入协议（`flow_cls_offload`：`nf_flow_table_offload.c:1199-1243`、`:886-960`）可以直接照搬到 M8 的 `ndo_setup_tc`。但**它只是"把规则下发到表"的接口**，并不能解决 M2/stock fw4 卡住的"命中后无出口"——6856 是**用自研 Core0 微码替换了 stock fw4 的出口逻辑**，而不是在 stock fw4 上修出口。
   - M8 当前最确定的资产是 **p206 L2 ARL 硬件直转**（909–917 Mbps、CPU idle 99.5%、softirq 0%、IRQ36 仅背景；对照 CPU 桥 839–903 Mbps/idle 86–88%/≈0.5 核；`M8-hwaccel-WRAPUP.md:13,16`）。6856 主线均无此路径，说明它是 M8 独有的硬件能力，应优先做成产品特性。
   - 推荐顺序：**C（L2 ARL 硬件转发 + 标准 Linux 接入面） > B（移植 6856 式自研微码 + natc，重投入） > A（继续 stock fw4 出口，最小赌注，仅限 p222 一次验证）**。详见 §4。

---

## 1. 主线 bcm_sf2 / CFP（4709/4908）

### 1.1 驱动模型：DSA + b53（不是 netdev + TC）
- `bcm_sf2.c:1231-1271` `bcm_sf2_ops`（`struct dsa_switch_ops`）：`.get_tag_protocol = b53_get_tag_protocol`（`:1232`）、`.setup = bcm_sf2_sw_setup`（`:1234`）、`.port_bridge_join/leave = b53_br_join/b53_br_leave`（`:1252-1253`）、`.port_stp_state_set = b53_br_set_stp_state`（`:1256`）、`.set_ageing_time = b53_set_ageing_time`（`:1249`）、`.port_vlan_add/del = b53_vlan_add/del`（`:1258-1259`）、`.port_fdb_add/del/dump = b53_fdb_add/...`（`:1262-1264`）、`.port_mdb_add/del = b53_mdb_add/del`（`:1267-1268`）；**无 `ndo_setup_tc`/TC 项**。
- L2 表操作全部在 `net/dsa/b53/`（b53 公共库，4709/4908 及 53xx 系列共用），bcm_sf2 只提供 core 寄存器读写（`bcm_sf2.c:1088-1100` 附近的 `core_readl/core_writel` 翻译）。
- CPU 口（IMP 口，port 8）：`bcm_sf2_port_setup()` 里 `b53_brcm_hdr_setup(ds, port)` 设置 Broadcom tag（`bcm_sf2.c:185`，CPU 口分支 `:301`）；IMP 口特殊处理：`bcm_sf2_imp_setup()` 打开 `RX_BCST_EN | RX_MCST_EN | RX_UCST_EN`、清 `RX_DIS/TX_DIS`（`bcm_sf2.c:190-197`）；未知名/需 CPU 处理的帧靠 DSA tag 送上 CPU 口（`tag_brcm.c`，`b53_get_tag_protocol`）。**没有 ARL；也没有 "CPU trap code" 这类 RNR/RNR-fw 概念**。

### 1.2 CFP TCAM：key / action 构造
- 匹配引擎：`CORE_CFP_ACC` 间接访问（`bcm_sf2_regs.h:332`，`bcm_sf2_cfp_op()` 轮询 `:169-208`）；TCAM 操作 `OP_SEL_WRITE|TCAM_SEL`（`bcm_sf2_cfp.c:346-480` 附近，ipv4），IPv6 规则拆成两个 slice（`bcm_sf2_cfp.c:482-626`），用 `CHAIN_ID` 串联（`bcm_sf2_cfp.c:~700-830`，`bcm_sf2_regs.h:415` `CHAIN_ID_SHIFT=20`）。
- key 字段用 UDF 布局：`cfp_udf_layout`/`udf_tcpip4_layout`（`bcm_sf2_cfp.c:41`）、`udf_tcpip6_layout`（`:66`）；`bcm_sf2_cfp_slice_ipv4()`（`:263`）/`_ipv6`（`:482`）把 ethtool `ethtool_rx_flow_spec` 的 `m_u/m_v` 字段写进 TCAM key；`bcm_sf2_cfp_ipv4_rule_set()`（`:346`）/`ipv6_rule_set()`（`:627`）。
- **action**：`bcm_sf2_cfp_act_pol_set()`（`bcm_sf2_cfp.c:212-260`）写 `CORE_ACT_POL_DATA0`（`bcm_sf2_regs.h:385`）：
  `CHANGE_FWRD_MAP_IB_REP_ARL | BIT(port_num + DST_MAP_IB_SHIFT) | CHANGE_TC | queue_num << NEW_TC_SHIFT`（`bcm_sf2_cfp.c:226-228`，宏在 `bcm_sf2_regs.h:392,395,401`）——即**用 CFP 规则覆盖 ARL 查表得到的出端口，并指定出队列**；`DATA1 = rule_index << CHAIN_ID_SHIFT`（`bcm_sf2_cfp.c:239`）把规则 id 塞进 Broadcom tag，供 CPU/驱动识别；`ACT_POL_RAM`（`bcm_sf2_regs.h:342`）写入；policer 走 `RATE_METER_RAM`；最后置 `CORE_CFP_CTL_REG`（`bcm_sf2_regs.h:467`）对应 port 位。
- 规则插入：`bcm_sf2_cfp_rule_insert()`（`bcm_sf2_cfp.c:846-925`）：`ring_cookie = port_num * SF2_NUM_EGRESS_QUEUES + queue_num`（`:861`）；`RX_CLS_FLOW_WAKE` 特判强制到 CPU 口（`:855-860`）；`RX_CLS_FLOW_DISC`/非 user/cpu 口/越界 → `-EINVAL`（`:868-873`）；支持 VLAN（`FLOW_EXT`，：~875-900）、IPv4/IPv6 TCP/UDP；**没有 drop、trap、redirect-to-ifindex、mangle 动作**——所谓 "trap" 只是"目标 port = CPU 口"，走正常 DSA tag 上 CPU。
- 接入面：`bcm_sf2_get_rxnfc()`（`bcm_sf2_cfp.c:1104-1145`）与 `bcm_sf2_set_rxnfc()`（`:1147-1190`）：`ETHTOOL_GRXCLSRLCNT/GRXCLSRULE/GRXCLSRLALL`、`ETHTOOL_SRXCLSRLINS/SRXCLSRLDEL`；规则集 `rules_list` 维护、重复规则 `bcm_sf2_cfp_rule_cmp()` 去重、删除 `bcm_sf2_cfp_rule_del()`（`:970-1024`）。**用 `ethtool -N eth0 flow-type ... action N` 配置，不是 `tc filter ... flower`**（`U`：主线文档/工具链可理解为"硬件 flow steering via ethtool"）。

### 1.3 可借鉴 / 不可类比（对 BCM6858 XRDP/RNR：ARL + TCAM + NATC + BBH_TX）

| 主线 bcm_sf2 设计 | 可借鉴到 M8 | 不可类比/差距 |
|---|---|---|
| CFP 通过"覆盖 ARL 目标端口+TC"实现定向转发（`bcm_sf2_cfp.c:226-228`） | 概念同源：M8 的 TCAM 规则结果也可指向 vport/队列（我们 p217–p221 `tcam_flow` 正在做，`port/xrdp/xrdp_m3_probe_main.c:1165-1273`） | M8 TCAM 结果格式/动作位由 stock fw4 与 RNR 决定，主线 CFP 的 act_pol 位域不可照抄 |
| 规则用独立 table（TCAM/RAM）存储，key 用 UDF 拼接 | M8 的 TCAM key 构建已有（`xrdp_m3_tcam_flow` 等） | 主线 key 解析用 ethtool 字段布局；M8 无 UDF 概念，且 BCM6858 TCAM 条目格式需按 `rdd_tcam` |
| ethtool rxnfc 作为用户态接口 | M8 可加 ethtool rxnfc 作为可选调试面；但**OpenWrt 生态主流是 nft flowtable / bridge offload**，M8 应优先 `TC_SETUP_FT`/switchdev | 主线不提供 Linux TC/bridge offload 接入 |
| b53 公共库做 L2（FDB/VLAN/STP/老化/MIB） | 概念：L2 表项应由"公共层"统一管理（M8 应由驱动统一管理 ARL，不受 Linux bridge 当前 FDB 老化/同步能力限制） | 主线是真实交换机芯片+MDIO 总线寄存器；M8 是 XRDP 包处理引擎 + RNR 微码，L2 路径是"ARL hash + BBH"（`M8-hwaccel-e5-rootcause.md` §26 引 recon-stock），架构不同 |
| DSA tag/IMP 口把 CPU 当"第 9 个口" | M8 的 CPU 口是"host ring / vport"概念，类似"把 CPU 当普通目标 vport"（我们 p206 已验证 vport1/2/5 直达；SFP vport0 例外） | M8 没有 DSA/交换机 netdev 模型，不需要 Broadcom tag |
| CFP 直接改 ARL（CHANGE_FWRD_MAP_IB_REP_ARL） | 提示：M8 的 TCAM 若要"跳过 fw4 直接出帧"，更彻底的方案是 **TCAM → invoke bridge/ARL**（fw4 `0x1ED4 rule_based_resolution_invoke_bridge_ds` 已在 `e5-rootcause.md` §24 标出），而不是继续修 fw4 出口 | 主线无"流 cache/runner fw"层 |

---

## 2. 6856 开源 xrdp 驱动（`vendor/ref/crysister-bcm685xx/bcm6856_xrdp/`）

### 2.1 驱动形态与 TX/RX 路径
- 纯 6.18 内核源码驱动（`bcm6856_xrdp_main.c` 3161 行；`bcm6856_debug.c`/`bcm6856_mdio5.c`/`bcm6856_sbpm.c`/`bcm6856_serdes.c`；**无 DSA/switchdev**）。4 个独立 netdev（UNIMAC5/2/1/0 → port 5/2/1/0，port@0..5 见 DT），`bcm6856_xrdp_priv`。
- **TX 路径**：`bcm6856_ndo_start_xmit()`（`bcm6856_xrdp_main.c:1365`）：FPM pool2 取 token→`skb_copy_bits` 拷到 FPM buffer（零线性化）→写 **BBH host TX ring**（`BBH_HOST_TX_RING` 64×16B，`TX_RING_MODE=1`，doorbell）→ 由 BBH/RNR 发往 UNIMAC；发完由 BBH 自动释放 FPM。**不是直写 PD FIFO，也不进 CPU 软中断**。
- **RX 路径**：硬件把包写入 **BBH_RX ring**（`bcm6856_xrdp_main.c:557,569-570`，64×16B），`UBUS_SLV GIC_SPI 128` IRQ（`:3013-3040`、`bcm6856_rx_irq_handler():949`）→ `napi_schedule_irqoff()` → `bcm6856_rx_poll()`（`:967-1230`）取 ring 项、分配 skb 拷贝、`napi_gro_receive()`（`:1170`）上协议栈。`rx_synced` 头指针优化（`:649,665,1056-1083`）。
- **features**：`NETIF_F_HW_TC | NETIF_F_SG | NETIF_F_RXCSUM`（`bcm6856_xrdp_main.c:2616-2617`）——为 `tc_can_offload()` 打底（`netdev_ops` `:1836-1845`，`.ndo_setup_tc = bcm6856_ndo_setup_tc` `:1845`）。
- 固件加载：`bcm6856_xrdp_load_rnr_fw_name()`（`bcm6856_xrdp_main.c:435-678`）`request_firmware()`（`:444`）加载 4B 对齐/SRAM≤32KB 的 Core0 镜像，屏蔽 UBUS_SLV IRQ，写 INST0/CNTXT0，复位 fastpath 计数，置 `FP_ENABLE`；`load_rnr_fw` 模块参数默认 0（U-Boot 已启动 Core0 时不重载）；Kconfig `BCM6856_XRDP` 依赖 `OF && (ARCH_BCMBCA||COMPILE_TEST)`、select PHYLIB/OF_MDIO/FW_LOADER（`Kconfig`）；DT binding `brcm,bcm6856-xrdp-enet`（`DT_BINDINGS.md`）。
- debugfs `/sys/kernel/debug/xrdp/` + sysfs `/sys/kernel/bcm6856_rnr/`（`bcm6856_xrdp_main.c:3054-3057`；`bcm6856_debug.c`）。

### 2.2 `ndo_setup_tc` → `bcm6856_rnr_offload_ops`（不自己写表）
- `bcm6856_ndo_setup_tc()`（`bcm6856_xrdp_main.c:1802-1834`）：仅接受 `TC_SETUP_FT` 与 `TC_SETUP_CLSFLOWER`，`READ_ONCE(bcm6856_offload_ops)->setup_tc(ndev, port_id, type, type_data)` + `try_module_get(owner)`；**`TC_SETUP_BLOCK` 直接 `-EOPNOTSUPP`**。
- `include/linux/bcm6856_xrdp_offload.h`：`struct bcm6856_rnr_offload_ops { owner; setup_tc(ndev, port_id, type, type_data); police_tx(port_id, len); }` + `bcm6856_xrdp_register_offload/unregister_offload`。
- `bcm6856_natc.c`：
  - `:1838-1874` `bcm6856_rnr_setup_tc_ft()`：`if (type != TC_SETUP_CLSFLOWER) return -EOPNOTSUPP;`；`g_rnr_global_lock` + `rnr->lock`；按 `f->command`（`FLOW_CLS_REPLACE/DESTROY/STATS`）分派到 `flow_replace/destroy/stats`。
  - `:1877-1887` `bcm6856_tc_block_cb()`：`tc_can_offload(ndev)` 检查 + 仅 `TC_SETUP_CLSFLOWER` → `setup_tc_ft`。
  - `:1889-1956` `bcm6856_setup_tc_block()`：要求 `f->binder_type == FLOW_BLOCK_BINDER_TYPE_CLSACT_INGRESS`（`nf_flow_table_offload.c:1199-1215` 的 nft flowtable 恰好就是这个 binder！）；`FLOW_BLOCK_BIND`：`flow_block_cb_lookup/alloc(bcm6856_tc_block_cb, ...)` + `flow_block_cb_incref/add` + list 入 `rnr->block_cb_list` + `ft_bindings++` + `ft_bound_mask|=BIT(port_id)`；`UNBIND` 对称。
  - `:1948-1966` `bcm6856_rnr_setup_tc()`：`TC_SETUP_CLSFLOWER → setup_tc_ft`；`TC_SETUP_FT → setup_tc_block`；其余 `-EOPNOTSUPP`。
  - `:2353-2356` `bcm6856_natc_offload_ops = { .owner=THIS_MODULE, .setup_tc=bcm6856_rnr_setup_tc, ... }`；`:6699` `bcm6856_xrdp_register_offload()`；`:6777` unregister。
- **内核侧验证**：`net/netfilter/nf_flow_table_offload.c:1199-1243`：`nf_flow_table_offload_init` 设 `binder_type = FLOW_BLOCK_BINDER_TYPE_CLSACT_INGRESS`（`:1210` 附近），`nf_flow_table_offload_setup()` 直接 `dev->netdev_ops->ndo_setup_tc(dev, TC_SETUP_FT, bo)`（`:1243`），随后 `nf_flow_table_block_setup()` 把 `bo->cb_list` 挂到 flowtable 的 `flow_block.cb_list`；每条 flow 在 `:886-960` 里通过 `block_cb->cb(TC_SETUP_CLSFLOWER, &cls_flow, ...)` 变成 `FLOW_CLS_REPLACE`。→ 6856 的 `bcm6856_tc_block_cb` 就是这个回调。
- **适用范围注意**：因为 `bcm6856_rnr_setup_tc` 不接受 `TC_SETUP_BLOCK`，`tc qdisc add dev ... clsact; tc filter ... flower` 的常规 clsact 路径（`net/sched/cls_api.c:853` 用 `TC_SETUP_BLOCK`）在 6856 上会得到 `-EOPNOTSUPP`；**实际可用的是 nft flowtable + `flags offload`（TC_SETUP_FT）**。这与我们 OpenWrt fw4 现成的 `flowtable ft { ... flags offload }` 完全同路（`docs/plans/M8-hwaccel-openwrt.md:71-75`）。若想让 `tc filter flower` 也能用，驱动必须额外支持 `TC_SETUP_BLOCK`（6856 没做；M8 要同时兼容 nft flowtable 与 `tc flower`，应把 `TC_SETUP_FT`/`TC_SETUP_CLSFLOWER`/`TC_SETUP_BLOCK` 都实现）。`U`：6856 是否有内核补丁改动 cls_api 未逐行核对。

### 2.3 flow 规则解析与硬件结果布局
- `bcm6856_flow_replace()`（`bcm6856_natc.c:1362`）、`destroy`（`:1752`）、`stats`（`:1796`）；`bcm6856_flow_build_key()` 解析 `FLOW_DISSECTOR`（BASIC/IPv4/IPv6/PORTS/TCP/VLAN/PPPoE/META），表 0（IPv4, key16/res32, 8192 项）或表 1（IPv6, key32/res32）。
- 动作只支持：`FLOW_ACTION_REDIRECT`（`act->dev`→`bcm6856_resolve_egress_port`，VLAN 子接口推 VLAN：`:1413`）、`VLAN_PUSH/POP`（`:1455/:1466`）、`PPPOE_PUSH`（`:1474`）、`MANGLE`（ETH pedit、NAT IP/port、TTL set/dec：`:1483-1600`）、`ADD`（TTL 递减：`:1606`）；`PRIORITY`/`CSUM` 忽略（`:1621-1622`）；**无 `FLOW_ACTION_TRAP`/`DROP`/`GOTO`**（grep 无命中）——不匹配规则时内核/微码怎么处理是 6856 自己的策略（U）。
- 结果组装（`:1630-1718`）：`egress_port<7` 必填；SMAC/ENCAP 索引用 Core0 `PORT_SMAC_TBL`(0x240)/`ENCAP_TBL`(0x80)；写 res 字段：`data[8]=res_flags|VALID`、`[9]=egress_port`、`[10]=nat_flags`、`[11]=new_ttl`、`[12..15]=new_saddr`、`[16..19]=new_daddr`、`[20..21]=new_sport`、`[22..23]=new_dport`、`[24..29]=new_dmac`、`[30]=smac_idx`、`[31]=encap_idx`；`bcm6856_natc_add_cookie()`（`:1722`）写 key+res 到 DDR（`NATC_ENG_CMD=ADD`）。
- 表管理：`bcm6856_natc_init_table0/1`（`:230-360`）：DDR bins=8/4、`NATC_CS_ALL_OFF_RUN`（`DDR_EN|MULTI_HASH|NATC_EN`），`CACHE_UPD_ON_MISS` 故意清零（与 stock 6858 不同）；`NATC` 4 引擎、8 DDR 表、8192 entries、key 16/32B、res 32B（`bcm6856_natc.h`）；`NATC_CONTROL_STATUS` hit/byte 计数（`bcm6856_natc.c:1692` 注释：word0 bits[27:0] pkt、bits[31:28]+word1 bytes）。每次改表前 `bcm6856_core0_fp_pause()`（`0x82c00198/0x82c0019c`）或关 NATC。

### 2.4 Core0 微码与多核 worker（数据面）
- `rnr_natc_fastpath.S`（2599 行，clean-room GEN4 ISA 汇编，`rnr-asm.py` 汇编成 `/lib/firmware/bcm6856/rnr_natc_fastpath.bin`，`Makefile` 的 Build/Compile 段）：**Core0 内完成 NATC 查表 → 按结果改写 L2/L3 头 → 经 BBH_TX 发出**；同时做 Fake-IP 198.18.0.0/15 与 DNS:53 旁路、QUIC 丢弃、TCP/UDP flow 处理；Core0 SRAM 含 `ENCAP_TBL`、`PORT_SMAC_TBL`、`RX_FLOW_TABLE`、Host RX/TX Ring 映射（0x800/0xc00）、`FP_ENABLE`(0x19c) 等。
- `rnr_host_bridge.S`（378 行）：入口 `vec_boot`、`vec_trap`、`rx_entry`（Thread0→`0x82c00800` ring）、`tx_entry`（Thread1→BBH_TX 0x50/0xdc）；RNR 计数/RING 配置。
- `rnr_worker.S`（3820 行）：Cores 1..7 包驱动 worker 角色（TX_QOS / L7_DPI / RX_DMA / **HASH_FDB** / DOS / M2U / PKTGEN / SELFTEST），其中 Role 4 用 HASH 引擎（2112 项）做 L2 FDB 学习/port-move/MAC anti-spoof（`bcm6856_natc.h` `ENUM_BCM6856_RNR_ROLE_*`，`bcm6856_natc.c` 中 `fdb_table`/`hash` 路径 `:4374-4459`）。
- 用户态：`bcm6856-rnr-ctl`（`files/usr/sbin/bcm6856-rnr-ctl`）+ `/etc/init.d/bcm6856-rnr`（`apply`、`enable/disable`、`profile`、`natc`、`tcam`…）+ `/etc/config/bcm6856_rnr`（`enabled=1`、`mode='natc_fastpath'`、`fakeip_bypass=1`、`ipv6_fastpath=1`、`features natc_l3/natc_l2b/ipv6_offload/vlan_rewrite/pppoe_offload/hw_counters/fakeip_guard=1`、`cores: core1 tx_qos_engine ... core4 hash_l2_fdb`）。

### 2.5 对 6858/M8 的可移植性（Kconfig/DTS/文档）
- `Kconfig`：`config BCM6856_XRDP`（`exports` 只需 `OF && (ARCH_BCMBCA || COMPILE_TEST)`；select `PHYLIB/OF_MDIO/MDIO_DEVICE/FW_LOADER`）——与具体 SoC 关系只在寄存器/时钟/IRQ 表。
- DT：`brcm,bcm6856-xrdp-enet`，base 地址 0x82d00000（XRDP）、0x82c00000（BBH）、SBPM/BPCM/MDIO5 等（`DT_BINDINGS.md`），端口 phoned；**寄存器基址是 6856 专用**（6858 的 XRDP/BBH 基址见 M8 驱动），不可直接套用。
- 6856 的 `bcm6856_natc.ko` 里 **没有 ARL、没有 TCAM** 于数据面（TCAM 有 sysfs 控制但不在 flow_replace 路径）；L2 转发不接 Linux bridge，而是用 Core4 hash FDB 微码给 4 个 UNIMAC 口做"独立口"转发——**6856 不是交换机，是 4 口独立路由器**，所以不能直接作为"L2 桥接"参考。

---

## 3. 对照 M8

### 3.1 M8 现状（据现有代码/文档，不再复述全部）
- `port/xrdp/xrdp_m3_netdev.c:368-375` `netdev_ops` 只有 `ndo_open/stop/start_xmit/get_stats64/change_mtu/validate_addr`，**无 `ndo_setup_tc`、无 `ndo_set_features`、无 switchdev**；`:671-675` `features/hw_features/vlan_features/hw_enc_features/mpls_features` 全 0（**连 NETIF_F_HW_TC/NETIF_F_RXCSUM 都没有**）。
- 数据面今天全走 CPU host rings；p206 已把 L2 ARL 硬件转发打通（`M8-hwaccel-WRAPUP.md:13,16`：4 方向、909–917 Mbps、idle 99.5%、netdev rx=0、IRQ36 仅背景）；未做：未知 DA/FDB 同步、SFP vport0、老化/上限、多 bridge 隔离。
- M2/E5（NATC flow-cache）板测可命中（`hit=30 bytes=1920`），但命中后**无 L2 重写帧、无出口**；`M8-hwaccel-WRAPUP.md:17,240-247` 归因到 fw4 公共尾闸门 `results[2][15:8]==1`（`0x2674`），且 fw4 内未见命中后 `cmd=1` 发帧路径；§25 已验证 `0x1d90..` 分派、`0x266c` 特判、`0x2944` SPDSVC 落在 search handler 等。`docs/plans/M8-hwaccel-e5-rootcause.md`（2059 行，§1–§26）是完整证据链。
- M8 内核（OpenWrt）：`NF_FLOW_TABLE=m`、`NFT_FLOW_OFFLOAD=m`、`NET_SWITCHDEV=y`、`BRIDGE=y` 已开；**`NET_CLS_FLOWER/ACT/SCH_INGRESS` 全关、`BRIDGE_NETFILTER` 关**（`docs/plans/M8-hwaccel-openwrt.md:16,93-94`）；fw4 已生成 `flowtable ft { devices={...}; flags offload; }`（`:15,72-75`）。

### 3.2 (a) 若继续 stock fw4 路线：对照 6856 可能缺什么 + p222 最小实验
| 6856 有 | M8 现状（对照） | 假设/可做 p222 最小单变量实验 |
|---|---|---|
| NATC 结果 layout 由微码自定：`data[8]` VALID+res_flags、`[9]` egress_port、`[22..31]` 改写域——微码**自己发帧** | M8 stock fw4 的 `results[2]=0x80000000`（hit）被 dispatcher `0x2674` 读 `[15:8]==1` 卡住；exit 需走 `cmd=8`/`cmd=9` 的 DISPATCHER_REORDER 路径（`e5-rootcause.md` §26） | p222-1：驱动不写 NATC，而是通过 `e5_enable=0` + **fw4 TCAM forward 规则**（已备 `tcam_flow` debugfs）让 TCAM 直接命中、看是否同样 0 出口——分清 "NATC 命中" 与 "fw4 exit" 两个问题（`e5-rootcause.md` §26 建议 C） |
| `TC_SETUP_FT` 通过 `flow_block_cb` 绑定（natc `:1889-1956`） | M8 `netdev_ops` 无 `ndo_setup_tc`（`xrdp_m3_netdev.c:368-375`）；`features=0`（`:671-675`） | p222-2：先加 `NETIF_F_HW_TC` + 一个 **最小 `ndo_setup_tc(TC_SETUP_FT)` 桩**（只记录 binder/cb、回 `-EOPNOTSUPP` on replace），验证 nft flowtable `flags offload` 能清掉告警/回退；为后续接入打底。**这是纯接入面，不碰 fw4** |
| 固件由驱动 `request_firmware` 加载 / 或 U-Boot 起 Core0（`bcm6856_xrdp_main.c:435-678`） | M8 用 stock `data_path_init()` 加载 stock fw4；M8 已具备 RNR core0 寄存器/IRQ 访问、core1 profiling（`port/xrdp/xrdp_m3_probe_main.c:136-150,582-594`） | 无需改；仅需记录 stock fw4 现状（`bypass-analysis.md`） |
| `NATC` 每次改表前 pause Core0 fastpath 或关 NATC（`bcm6856_natc.c:230-360`） | M8 stock 下 host 直接写 NATC DDR 表（无 pause）；M2 命中计数延迟 8–300 s | p222-3：若继续 M2，测 "写表前关 NATC_EN / 后开" 是否让 p221 的 hit 立即可见且降低 117–300s 延迟（低风险，纯寄存器） |
- **判断**：6856 的 host 侧配置（`natc_control_status` 位、表 layout、结果字节映射）与 stock 6858 fw4 完全不同（`bcm6856_natc.c:230-360`、`:1630-1718` vs `e5-rootcause.md` §13）。stock fw4 的出口/分派（`0x1d90..`、`0x266c/0x2674`、`cmd=8` 都是 fw4 内部 `bb_msg` 到 DISPATCHER_REORDER）**不是 host 侧表项问题**——它缺的是 0x266c→0x2944 分支、0x2b18 等以外的发帧链路（§25/§26 已穷举未见 `cmd=1 b14=1` 的 TX BBH 发送）。继续 stock 路线性价比低。

### 3.3 (b) 移植 6856 路线：自研 Core0 微码 + `natc` 类 kmod（替换 fw4 的 NATC 数据面）
- **要补的东西**（按工作量）：
  1. **RNR 多核运行环境**：M8 已经有 RNR core0 regs/IRQ 访问（`xrdp_m3_probe_main.c:136-150`）、core1 profiling（`:582-594`）、p201 基线里对 RNR/QM/BBH_TX/SBPM/ITR 的实测经验（`docs/plans/M8-hwaccel-WRAPUP.md` 相关）。但 6856 的 `rnr_host_bridge.S`/`rnr_worker.S`/`rnr_natc_fastpath.S` 是基于 6856 SRAM map/BBH 译码写的；**6858 的 BBH_TX/SBPM/FPM/QM/NATC 地址与队列模型不同**（M8 `data_path_init`/host rings）。需要重写而非照搬。
  2. **Core0 控制权**：stock fw4 由 `data_path_init()` 加载并在 core0 上跑 dispatcher/processing；要换成自研 core0 微码，等于**停用/替换 stock runner fw 的数据面**——M8 的 p206 L2 硬件桥依赖 stock ARL 路径（不依赖 fw4 数据面，fw4 计数为 0，`e5-rootcause.md` §26），所以理论上可以保留 ARL 硬件桥 + 另起 core0 微码只处理 NATC/TCAM 流（但两者共存是否冲突、core0 只能跑一个镜像：U，需要查 `data_path_init` 是否把 core0 全部让给 fw4）。
  3. **固件加载/用户态**：`request_firmware` + `/lib/firmware/` + sysfs 配置 + 用户态 `*-ctl`（可参考 6856 约 3–4 人周？U）。
  4. **接入层**：M8 netdev 已有 `port/xrdp/xrdp_m3_netdev.c`；需加 `ndo_setup_tc(TC_SETUP_FT/CLSFLOWER/BLOCK)` + `NETIF_F_HW_TC` + flow_block_cb；`flow_replace` 翻译 nft flowtable/tc flower → TCAM/NATC 表（6856 的 key 解析可大量复用，但结果格式要按 M8/自研微码重定义）。
  5. **NAT/路由语义**：6856 natc 做 NAT 改写、VLAN/PPPoE push/pop、TTL、SMAC 替换；M8 的 WAN/LAN 拓扑是 fw4 NAT + 路由，需明确哪些 flow 由硬件接管（仅已建立 conntrack 流，首包仍上 CPU），以及 NAT 端口分配/回程流、MTU/分片、PPPoE（若有）等。
- **风险**：高。等于换掉 BCM 的 stock runner 数据面，M8 上无先例（M9 只做到诊断/小实验）；一旦 core0 fw 替换失败，可能连带影响 p206 L2 ARL 硬件桥与 M8 生产稳定（虽然 p206 路径理论不走 fw4）。工作量估计：**数十人天到数人月**（微码重写+调试+板测）。
- **价值**：最高——一旦跑通，LAN↔WAN NAT 卸载、L2 FDB、NAT 硬件计数全部可做，且不依赖 stock fw4 的死胡同。

### 3.4 (c) 只做 L2 ARL 硬件转发 + 标准 TC offload 接入面（不碰 fw4 出口）
- **目标**：把 p206 已通的 L2 ARL 直转产品化：`m3lan*`/`m3sfp0` 多口同 bridge 的已知 SA/DA 帧走硬件直转不进 CPU；未知 DA 泛洪/上 CPU；FW4/管理流量（ARP/ICMP/SSH/DHCP）仍可上 CPU；Linux 侧通过标准接口可观察/控制。
- **M8 需加的最小代码**：
  1. `ndo_setup_tc`（`switchdev` 或 `TC_SETUP_BLOCK`/`TC_SETUP_CLSFLOWER`/`TC_SETUP_FT`）+ flow_block_cb，至少支持：
     - `TC_SETUP_CLSFLOWER` + `FLOW_ACTION_REDIRECT`/`TRAP`/`DROP` → 写 TCAM（M8 已有 `tcam_flow` 基础，`xrdp_m3_probe_main.c:809-821,1259-1273`）或 ARL；
     - `TC_SETUP_FT`（nft flowtable）→ 写 NATC（但 M2 fw4 出口未通，**可先只支持 L2/TCAM 转发路径**，把 TC_SETUP_FT 的 L3 部分标 `-EOPNOTSUPP` 回退软件）；
     - `TC_SETUP_BLOCK`（桥/`tc filter`）→ `switchdev`/FDB 通知。
  2. **FDB 同步**：注册 `netdev_notifier`/`switchdev`（`switchdev_port_fdb_add/del`、`SWITCHDEV_FDB_ADD_TO_DEVICE` 的 `fdb->offload`/`notified` 标记）或 bridge `ndo_fdb_add` → 驱动 `arl_add/del` 写 ARL 表（M8 已有 ARL 写入口，`xrdp_m3_probe_main.c:363-390,1767-1788` 的 `arl_add_mac`/`arl_del_mac`/`arl_learn` 调试入口可改造为正式接口）。
  3. **ARL 自学习/老化/上限**：驱动侧定时/按硬件 `arl_learn` 学习（p206 已用 `arl_learn=1`），老化 300s（`arl_age_sec=300`，`xrdp_m3_probe_main.c:390`）；上限/超限回退；多 bridge 的 vport 映射/隔离（`bridge_iso_map=0x3f`，p206）。
  4. **CPU 兜底**：未知 DA、广播/组播、ARP/ICMP/SSH/DHCP 需 `trap`/`def_flow`（`def_flow=1` 默认 trap CPU，`xrdp_m3_probe_main.c:214-220`）；参考 6856 的 `FLOW_ACTION_TRAP` 缺失（它们没有 trap 概念，因为它是路由器口）；M8 的"DSA switch CPU 口 = 主机口"需自定义 trap port（vport/host ring）。
  5. **OpenWrt 配置**：`/etc/config/firewall` 无需 flowtable（L2 桥接由驱动完成，不经过 nft）；如需 `tc filter` 可执行文件需确认 busybox/iproute2（`docs/plans/M8-hwaccel-openwrt.md:81`），且当前内核 `NET_CLS_FLOWER` 等关闭，**若走 tc flower 必须重编内核开启 NET_CLS_ACT/CLS_FLOWER/SCH_INGRESS**（`:16`）；走驱动自学习或 nft flowtable 则不需改内核配置。
- **可行性**：高（p206 已证明硬件能力；剩余是软件工程：FDB 同步/边界/测试）。风险中低。

---

## 4. 推荐路线与第一版实施任务清单（仅调研结论，不改代码）

### 4.1 优先级
1. **P0（推荐立即做）— 路线 C：L2 ARL 硬件转发产品化 + 标准接入面最小闭环**
   - 理由：唯一已板测验证（909–917 Mbps/CPU 99.5% idle）；与主线/6856 学习成本无关，是 M8 已有硬件的自然收口；解决 OpenWrt 多口桥接吞吐问题。
   - 边界：只做 **L2 已知 DA 硬件 FWD + 未知 DA/管理流量 trap CPU**；L3/NAT 仍走 Linux 软件栈/flowtable 软件路径。
2. **P1（可选、中期）— 路线 B：移植 6856 式自研 Core0 微码 + `natc` kmod** 做 L3/L4 offload（LAN↔WAN NAT）
   - 需先做可行性实验（core0 控制权/与 stock fw4 共存），再决定是否投入；工作量数十人天起。
3. **P2（暂停/低优先）— 路线 A：继续 stock fw4 出口**
   - 作为 P0 的旁支，仅保留 1 次 p222 TCAM-forward 实验（见 3.2）；若仍 0 出口，正式冻结。

### 4.2 第一版实施任务清单（路线 C）
| # | 任务 | 依赖/改动点 | 验收判据（板测） | 回滚 |
|---|---|---|---|---|
| T1 | **FDB 同步**：实现 bridge/switchdev FDB 通知 → ARL 表 | 驱动 `xrdp_m3_netdev.c`/`xrdp_m3_probe_main.c` 增加 `ndo_setup_tc`/`switchdev`/`netdev_notifier`，把 `arl_add_mac/arl_del_mac` 调试入口正式化；内核 `CONFIG_NET_SWITCHDEV=y` 已开（openwrt.md:16） | 桥内主机 MAC 动态出现；`arl_dump` 项与 bridge FDB 一致；老化（300s）后可重学 | 保留 static `arl_add_mac` 与 `arl_learn=0` 开关；`bridge_iso_map` 恢复 0 即回退软件桥 |
| T2 | **ARL 自学习/泛洪/未知 DA trap** | 打开 `arl_learn=1`；配置 def_flow/trap 目标；未知 DA/广播/组播走 CPU 不丢；vport1/2/5 + SFP vport0（补 bridge hash 条目，`M8-hwaccel-WRAPUP.md:245`） | 已知 SA/DA 双向硬件直转（`m3lan*/m3sfp0 rx=0`、`RX` 不进 CPU）；未知 DA 1 帧到 CPU 并广播；ARP/ICMP/SSH/DHCP 正常 | 关闭 `arl_learn`/清 ARL；`bridge_iso_map=0` 回退 |
| T3 | **多口/多 bridge 隔离与上限** | `bridge_iso_map`、WAN（m3lan0）不进桥 / 或独立 vport 隔离；ARL 表上限/冲突处理；SFP vport0 | 多口（含 SFP）互转；跨 WAN 不泄露（隔离）；不超表 | 隔离 map 恢复；禁 SFP vport0 L2 |
| T4 | **<待确认> 标准接入面最小桩** | `features \|= NETIF_F_HW_TC`；`ndo_setup_tc` 支持 `TC_SETUP_CLSFLOWER`/`TC_SETUP_FT`/`TC_SETUP_BLOCK`（先 redirect/TCAM，L3 NAT 返回 `-EOPNOTSUPP` 回退软件）；`flow_block_cb` | `tc filter flower skip_sw`/nft flowtable 不报错、计数可见；软件路径不回归 | 关闭 feature/去掉 ndo_setup_tc |
| T5 | **统计与判据** | 驱动 stats/ARL 计数；OpenWrt 观察脚本 | 见 §4.3 判据 | — |

### 4.3 板测判据（路线 C）
- **硬件加速证据**：发流期间 `m3lan*/m3sfp0` 的 `rx_packets` 不增长（或仅管理帧）、`/proc/interrupts` IRQ36（主机 RX）不增长、BBH_RX 计数不增长、`softirq` 占比≈0、CPU idle≈空载（p206 基线：idle 99.5%，对照 CPU 桥 idle 86–88%）；`arl`/`vport` 命中/计数增长；吞吐 ≥ p206 基线 909–917 Mbps（线速 ~948–956 Mbps）。
- **功能正确性**：ARP/ICMP/SSH/DHCP 正常回复（管理流量上 CPU 可证明：发流同时 ping 通/ssh 保持）；未知 DA 首次上 CPU 后学成，第二次起硬件直转；老化后可重新学；多口并发/多 MAC 正确。
- **回滚判据**：若出现 ARL 错转/丢管理帧/表满导致断网，`arl_learn=0` 或 `bridge_iso_map=0` 立即回到 CPU 桥；板级回滚需重启（硬件表不清）。

---

## 5. 风险表 / 未知点

| 风险/未知 | 说明 | 缓解/验证 |
|---|---|---|
| DRIVER 无 `ndo_setup_tc`/`features=0`（`xrdp_m3_netdev.c:368-375,671-675`） | 任何标准 TC/bridge offload 接口都需新增；且内核 `NET_CLS_FLOWER/ACT/SCH_INGRESS` 现为关闭（`openwrt.md:16`） | 先做 T4 最小桩；走驱动自学习可不改内核配置 |
| ARL 表操作并发/锁 | M8 驱动 ARL 写与自学习/通知可能并发（`arl_add/del` 路径未见锁保护，U） | 实现 T1 时加 mutex；避免在 softirq 写表 |
| 老化/FDB 同步 vs Linux bridge | Linux bridge FDB 有 `ageing_time`/notified/offload 状态机；驱动自学习会与 bridge 状态不一致（U） | 优先 switchdev/notifier 显式 offload 标记；先用静态表+`arl_learn` 并存验证 |
| SFP vport0 无 bridge hash 条目 | p205/p206 证实缺失（`M8-hwaccel-WRAPUP.md:245`） | T2/T3 前先补 vport0（改动在 bridge/vport 配置） |
| 多 bridge/多 WAN 隔离 | `bridge_iso_map` 是全局 6-bit 隔离映射；多 bridge 需精细 map | 先单 bridge（br-lan），WAN 不加入；明确不做跨 bridge 转发 |
| 广播/组播泛洪不硬转 | 未知 DA/BC/MC 目前上 CPU；ARL 泛洪项是否支持（`arl_mcast_fwd` 已有参数，`xrdp_m3_probe_main.c:384`） | 先让 BC/MC 走 CPU（软件桥泛洪），仅单播已知 DA 硬转；后续再看 `arl_mcast_fwd` |
| MTU/分片/VLAN | 硬件转发对 VLAN tag/MTU 限制（M8 驱动 `mtu_size`、bridge 默认 1500）；m3lan 未开 VLAN offload | T3 实测 1500/1522；VLAN 场景先不承诺 |
| fw4/nft 旁路 | L2 硬件桥**不经过 netfilter**（p206 路径）：桥内互转的帧不受 fw4/防火墙/流量统计/IPS 约束，可能**绕过安全策略** | 产品决策：L2 桥接只在 LAN 内部（br-lan），WAN 侧仍走 fw4/CPU 路由；文档明示；如需过滤可 TCAM 限口 |
| 6856 微码移植不确定性 | core0 在 M8 由 stock fw4 占用，替换/共存未知；M8 无 6856 的 HASH/ENCAP 表对应物（需按 6858 重写） | 路线 B 前先做 1 个 spike：能否在不影响 p206 L2 的情况下加载最小自研 core0 镜像（U） |
| stock fw4 出口问题（M2） | NATC 命中后无出口（§25/§26）；继续投入风险高 | 只做 p222-1 一次 TCAM-forward 对照；无果则冻结 |
| 6856 的 `TC_SETUP_BLOCK` 缺失 | 6856 只支持 nft flowtable（TC_SETUP_FT），不支持 `tc filter ... clsact`；M8 若要两者都支持需自行补 `TC_SETUP_BLOCK` | T4 同时实现两种协议；`U` 6856 内核侧是否额外打补丁未完全核对 |

---

## 6. 证据索引

**主线（4709/4908）**
- `linux-6.18.69/drivers/net/dsa/bcm_sf2.c`：`160-200`（`bcm_sf2_port_setup`：SW_FWDG_EN/CORE_SWMODE、MII_DUMB_FWDG_EN、TC2QOS、`b53_brcm_hdr_setup`:185、IMP_CTL:190-197）；`1058-1086`（`bcm_sf2_sw_setup`：逐口 setup/IMP、`b53_configure_vlan`、`b53_enable_mcast_snooping`）；`1231-1271`（`dsa_switch_ops`：`get_rxnfc/set_rxnfc`:1264-1265、`b53_*` FDB/VLAN/bridge/STP/MDB、`get_tag_protocol`:1232）。
- `linux-6.18.69/drivers/net/dsa/bcm_sf2_cfp.c`：`41,66`（UDF 布局）；`169-208`（`bcm_sf2_cfp_op` 轮询 CORE_CFP_ACC）；`212-260`（`act_pol_set`：CHANGE_FWRD_MAP_IB_REP_ARL、DST_MAP_IB_SHIFT、CHANGE_TC、NEW_TC_SHIFT、CHAIN_ID、ACT_POL_RAM）；`263/482`（slice ipv4/ipv6）；`346/627`（ipv4/ipv6 rule_set）；`846-925`（`rule_insert`：ring_cookie、RX_CLS_FLOW_WAKE:855-860、RX_CLS_FLOW_DISC:868-873）；`926`（`rule_set`）；`970-1024`（`rule_del`）；`1104-1145`（`get_rxnfc`）；`1147-1190`（`set_rxnfc`）。
- `linux-6.18.69/drivers/net/dsa/bcm_sf2_regs.h`：`332`（CORE_CFP_ACC=0x28000）、`342`（ACT_POL_RAM）、`385`（CORE_ACT_POL_DATA0=0x28140）、`392`（NEW_TC_SHIFT=10）、`395`（DST_MAP_IB_SHIFT=14）、`401`（CHANGE_FWRD_MAP_IB_REP_ARL）、`415`（CHAIN_ID_SHIFT=20）、`467`（CORE_CFP_CTL_REG=0x28400）。
- `bcm_sf2.c`/`bcm4908_enet.c`/`bcmsysport.c` 均无 `ndo_setup_tc`/`TC_SETUP_*`（grep 无命中）。
- 框架侧：`net/netfilter/nf_flow_table_offload.c:1199-1243`（`binder_type=FLOW_BLOCK_BINDER_TYPE_CLSACT_INGRESS`、`ndo_setup_tc(TC_SETUP_FT)`、block cb_list 挂接）、`:886-960`（`flow_offload_tuple_add`→`block_cb->cb(TC_SETUP_CLSFLOWER)`）；`include/net/flow_offload.h:575-579`（5 种 binder_type）；`net/sched/cls_api.c:853`（`TC_SETUP_BLOCK`）。

**6856 开源 xrdp**
- `vendor/ref/crysister-bcm685xx/bcm6856_xrdp/bcm6856_xrdp_main.c`：`435-678`（`load_rnr_fw_name`，`request_firmware`:444）；`557/569-570`（BBH_RX_RING）；`949`（rx_irq_handler）；`967-1230`（rx_poll，`napi_gro_receive`:1170）；`1299-1350`（napi enable/disable）；`1365`（`ndo_start_xmit`）；`1802-1834`（`ndo_setup_tc`：仅 FT/CLSFLOWER→`ops->setup_tc`）；`1836-1845`（`netdev_ops`，含 `.ndo_setup_tc`:1845）；`2616-2617`（`NETIF_F_HW_TC|SG|RXCSUM`）；`3013-3040`（irq/napi 注册）；`3054-3057`（debugfs/sysfs）。
- `vendor/ref/crysister-bcm685xx/bcm6856_xrdp/Kconfig`、`DT_BINDINGS.md`。
- `vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/kmod/bcm6856_natc.c`：`230-360`（NATC table0/1 init、`NATC_CS_ALL_OFF_RUN`、`CACHE_UPD_ON_MISS` 清零）；`785`（TC_SETUP_FT comment）；`1362`（`flow_replace`）；`1413/1455/1466/1474/1483-1600/1606/1621-1622`（动作解析，无 TRAP/DROP）；`1630-1718`（结果字段 res.data[8..31]）；`1722`（add_cookie）；`1752`（destroy）；`1796`（stats）；`1838-1874`（`rnr_setup_tc_ft`）；`1877-1887`（`tc_block_cb`）；`1889-1956`（`setup_tc_block`）；`1948-1966`（`rnr_setup_tc`）；`2353-2356`（`bcm6856_natc_offload_ops`）；`4374-4459`（fdb 表路径）；`6699/6777`（register/unregister offload）；`1692`（hit/byte 计数布局）。
- `.../bcm6856-rnr-offload/kmod/bcm6856_natc.h`（NATC/QM/FPM/RNR 基址、NATC 4 eng/8192 entries/key16-32B/res32B、roles、features）；`runner/rnr_natc_fastpath.S`（Core0 数据面、SRAM map）、`runner/rnr_host_bridge.S`（rx_entry/tx_entry 0x154/0x308）、`runner/rnr_worker.S`（Core1..7 roles，Role4 hash_l2_fdb）、`runner/rnr-asm.py`。
- `.../bcm6856-rnr-offload/Makefile`（rnr-asm 汇编固件安装 `/lib/firmware/bcm6856/`；`kmod` 打包；`KCONFIG=CONFIG_NET_TC_SKB_EXT=y`）；`files/etc/config/bcm6856_rnr`、`files/etc/init.d/bcm6856-rnr`、`files/usr/sbin/bcm6856-rnr-ctl`。
- `vendor/crysister/bcm685xx-immortalwrt/target/linux/bcmbca/files-6.18/include/linux/bcm6856_xrdp_offload.h`（`struct bcm6856_rnr_offload_ops`、register/unregister）。

**M8 现状与基线**
- `port/xrdp/xrdp_m3_netdev.c:368-375`（`netdev_ops`，无 setup_tc）、`:671-675`（features=0）。
- `port/xrdp/xrdp_m3_probe_main.c`：`214-228`（`def_flow`/`def_flow_action`/`def_flow_mode`/`def_flow_sel`）；`363-390`（`arl_add_mac/arl_add_vport/arl_learn/arl_age_sec/arl_mcast_fwd`）；`414-416`（`e5_enable` 默认 0）；`809-821`（`tcam_trap` drv_tcam_rule_add/lkup）；`1165`（tcam_flow 需 e5_enable）；`1259-1273`（`tcam_flow` add/lkup/find）；`136-150`（RNR core0 regs 偏移）；`582-594`（rnr_trace core1）；`2928-3075`（E5 compose/addfwd）；`3411-3419`（M9 FPM 诊断）。
- `docs/plans/M8-hwaccel-WRAPUP.md:13,16,17,240-247`（p206 L2 吞吐/CPU 量化、M2 暂停、SFP vport0、待办）。
- `docs/plans/M8-hwaccel-openwrt.md:15,16,71-75,81,93-94,154-168`（fw4 flowtable 现状、内核配置清单、TC flower/flowtable 方案对比）。
- `docs/plans/M8-hwaccel-e5-rootcause.md`（§1–§26；fw4 反汇编与 p208–p221 根因）；`docs/plans/M8-hwaccel-perf-results.md`（p206/p206c0 量化）。
