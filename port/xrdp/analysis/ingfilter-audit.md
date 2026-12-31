# ingfilter-audit — p128 ingress_filter ARP trap 离线核对

Task: task-82。只读源码，未改 main.c/ko/板子；仅写本文件。核对对象为 p128 使用的 `ing_filter_mask=0x1000 ing_filter_action=0x1000`。

## 1. 结论先行

1. **bit12 确实是 ARP，且到 ring4 的整条配置链在源码层面全部正确、无缺失初始化**（除需确认 p128 实际带的 `ring34=1`）：
   - `INGRESS_FILTER_ETYPE_ARP = 12`（`port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:8706`），mask/action 应为 `1<<12 = 0x1000`；
   - ARP bit 的 L2 reason 映射为 `CPU_RX_REASON_ETYPE_ARP = 34`（`rdd_ingress_filter.c:45`，`rdd_data_structures_auto.h:8524`）；
   - probe `reason_tc(34)` 返回 TC1（`port/xrdp/xrdp_m3_probe_main.c:2061-2077`，case 34 在 :2067）；ring34 active 时 TC1→RXQ4（`:2080-2103`，high_q=M3_CPU_HIGH_RING=4，:550-551）；
   - ring4 在 `xrdp_m3_create_r34_ring(4,...)` 创建（`:2969-2990`），threaded IRQ 在 `xrdp_m3_irq_setup()` 请求并使能 bit `1<<4=0x10`（`:3316-3379`）；p118/p125 实测 `rx4=40 hwirq=164 SPI 132`、`bits=0x18 rc=0 ier=0x19`（`port/owrt-test/logs/p118-run-console.txt:43,45`；`p125-dmesg.txt:264-277`）。
2. **寄存器/结构布局核对无误**：
   - profile 表：image4 基址 `0x1700`，大小 `0x80`，16 项 × 8B（`rdd_runner_defs_auto.h:1012-1016`）；L2 reason 表在 `0x16d0` 16B（`:1002-1006`）；`RDD_INGRESS_FILTER_L2_REASON_TABLE_SIZE=16`（`rdd_data_structures_auto.h:6170`）。
   - `RDD_INGRESS_FILTER_CTRL_DTS`（LE，`rdd_data_structures_auto.h:6204-6218`）：word0 = `enable_vector[30:0]` + reserved bit31；word1 = `action_vector[30:0]` + `cpu_bypass` bit31（宏以 byte 偏移 +4、bit7 访问，`:6224-6231`）。**本树没有 redirect/redirect_action 字段**（全树 grep `INGRESS_FILTER.*REDIRECT`/`redirect_action` 无结果）；action 语义只有 `rdd_filter_action_drop=0`、`rdd_filter_action_trap=1`（`rdd_ingress_filter.h:38-42`）；stock `rdpa_filter_ex.c:232-252` 将 enabled 置 enable bit、`action==host` 置 action bit，即 0x1000/0x1000 = 启用 ARP 且 trap，语义正确。
   - 写入顺序：`rdd_ingress_filter_profile_cfg()` 先写 enable_vector（word0），再写 action_vector（word1，32 位写回 bit31=0 因 action=0x1000），`rdd_ingress_filter.c:75-79`；`cpu_bypass` 保持 0（readback 应为 0）。
   - 读回用的 `RDD_INGRESS_FILTER_CTRL_ENABLE_VECTOR_READ_G/ACTION_VECTOR_READ_G/CPU_BYPASS_READ_G` 与写入同宏族（`xrdp_m3_probe_main.c:2685-2693`），预期日志 `rb_enable=0x00001000 rb_action=0x00001000 cpu_bypass=0`。
3. **profile=0 可用、vport 1..5 都写到，且写入发生在 module_init 之后**（这是关键顺序，已核对无覆盖）：
   - `data_path_init()`（`xrdp_m3_probe_main.c:6335`）→ `rdd_data_structures_init()`（`port/rdpa-core/rdp_subsystem/data_path_init.c:1265/1267`）→ `rdd_proj_init()`（`rdd_init.c:1061`）→ `_rdd_module_init(&ingress_filter_module)`（`rdd_init.c:1331`）执行 `rdd_ingress_filter_module_init()`：把 16 个 profile 的 enable/action 清 0，写 `res_offset` 到 `RDD_INGRESS_FILTER_CFG`，写 16 项 L2 reason 表（`rdd_ingress_filter.c:34-63`）。
   - 之后 `run_m3_rx()`（`xrdp_m3_probe_main.c:6374`）才调 `xrdp_m3_init_flow_vport()`，在 `:2668-2698` 写 vport profile 与 profile 表；随后 `tcam_setup`（:6391）与 `lport_bringup`（:6403）。因此 module_init 不会清掉探针写入。
   - vport 1..5 循环 `xrdp_m3_vports`（`RDD_LAN0_VPORT..LAN4`，`:2135-2138`）均调用 `rdd_ingress_filter_vport_to_profile_set(vport, 0)`；该函数在非 BCM63158 编译分支调用 `rdd_ag_processing_vport_cfg_ex_table_ingress_filter_profile_set`（`rdd_ingress_filter.c:66-73`），写 `RDD_VPORT_CFG_EX_TABLE`（image4 `0x1b80`，40 项，`rdd_runner_defs_auto.h:1082-1086`）每项 byte0 bits0-5（`rdd_data_structures_auto.h:6626-6629`；setter 校验 `profile<64`，`rdd_ag_processing.c:158-166`）。本树 `vport_cfg_table_ingress_filter_profile_set` 不存在（grep 无），故 `BCM63158` 未定义、ex 表路径正确。
   - profile 0 合法：stock 分配循环从 profile=0 开始（`rdpa_filter_ex.c:138,168-174`），module init 也初始化 0..15；stock 端口默认值 0x3f=63 是表外值（表示未绑 profile，`rdd_bridge.c:108`），探针设 0 且表项 0 已写即为有效启用。bridge hash ctx 同步设 `ingress_filter_profile=0`（`xrdp_m3_probe_main.c:2216-2217`），避免 stage 后段使用 hash ctx 时回到 0x3f。
4. **无需额外 BPCM/端口初始化**：BPCM 只负责 stage2 的 XRDP/QM power/reset（`xrdp_m3_probe_main.c:8,93-109`），ingress_filter 属 image4 classification 模块，`data_path_init` 已完成 module cfg/res_offset/L2 reason 表初始化；vport_cfg_ex profile 已写，无需额外 port cfg。

## 2. p128 预期日志（正/负判定标准）

需要 p128 的 insmod 参数含 `stage=3 ring34=1 ing_filter_mask=0x1000 ing_filter_action=0x1000`（`tcam_trap` 可为 0；`bridge_hash=1` 默认）。

### 若配置生效，应看到：
1. 写入阶段：
   - `xrdp_m3: ing_filter profile=0x0 mask=0x00001000 action=0x00001000 vports=1..5 rb_enable=0x00001000 rb_action=0x00001000 cpu_bypass=0`（`:2694-2697`）；
   - bridge hash 行 `... ing_profile=0x0`（`:2216-2244`）；
   - `tables programmed: ... TC0->RXQ3, TC1->RXQ4 ...`（`:2108-2109`）；
   - `stock CPU rings active: ring3(TC0/LOW)=yes ring4(TC1/HIGH)=yes`（`:2989-2990`）；
   - `xrdp-rx4: virq=40 hwirq=164 (SPI 132) rxq=4 ring=4` 和 `ring34 irq setup done rx3=39 rx4=40 bits=0x18 rc=0 ier=0x19 isr=0x0`（`:3330-3332,3372-3374`；p118/p125 已实证）；
   - `diag ing_filter[stage3] enabled mask=0x1000 action=0x1000 profile=0x0`（diag 函数 `:5239-5259`）。
2. 流量阶段（host LAN1/vport2 ARP）：
   - 每帧 ARP（或至少首帧后连续帧）出现 `xrdp_m3: rx4 packet seq=N ring=4`（`:2033-2034`）；
   - 随后 `RX#N ... vport=2(LAN1) ... reason=34 rdata=0x... size=60 dst=ff:ff:ff:ff:ff:ff ... etype=0x0806`（`reason=34` 是硬判据）；
   - `tx.auto_reply` 打开时出现 `tx: auto-reply ...`（`:2037-2038`）；
   - 预期不再只堆 q268（trap 通常重定向到 CPU 而不继续 flood copy；即使同时有 copy，ring4 的 `rx4 packet/reason=34` 即算成功）。

### 若阴性（无 `rx4 packet`、无 reason=34、q268 仍增长），按此顺序排障：
1. **先看 rb 行和 diag 行**：若 `rb_enable/rb_action` 不是 0x1000 或 profile 不是 0x0，问题在写入/覆盖；若正确但无 trap，进入 2。
2. **确认 `ring34=1` 且 `ier=0x19`**：p128 若漏传 ring34，则 `ring34_active()=false`，reason34 会按 TC0→RXQ0（ring0，`M3_RXQ=0`）；此时即使 ingress_filter 生效也只会看到 `rx0`/RX# reason=34 而非 `rx4`。这是最容易被误判为“ingress_filter 无效”的配置问题（`:615-622,2083-2102`）。
3. **最小下一改动（诊断优先级）**：
   - **先做 drop 对照**：用 `ing_filter_mask=0x1000 ing_filter_action=0x0000`（enable=1, action=0 → drop）发包。若 ARP 完全消失/不进 q268，则 ingress_filter 生效、此前是 action bit 语义/写序问题；若 ARP 仍进 q268，则整个 ingress_filter 阶段对 LAN→CPU 稳态未执行（与 TCAM 同层问题）。
   - **换非 0 profile**：在 port/xrdp 把 `XRD_ING_FILTER_PROFILE` 从 0 改为 1（同时保持 vport_cfg_ex 与 bridge hash ctx 都是 1），排除“profile 0 被微码当作无 profile/默认”的硬件语义。
   - **把 ing_filter 写入移到 lport bring-up 之后重写一次**（当前 `:2668-2698` 在 `:6374 run_m3_rx` 内、lport `:6403` 之前）：在 `xrdp_m3_lport_bringup()` 返回后再次调用 `rdd_ingress_filter_profile_cfg(0, 0x1000, 0x1000)` + vport profile 设置，排除 lport/XLMAC 初始化覆盖或入口 profile 采样时刻问题。
   - **补读回**：在 lport 完成后读取 `RDD_VPORT_CFG_EX_TABLE` 的 vport1..5 profile 字段、`RDD_INGRESS_FILTER_PROFILE_TABLE` 0 项 word0/word1、`RDD_INGRESS_FILTER_L2_REASON_TABLE[12]`（应=34），确认硬件内存中值未被清。
   - 以上仍无效，则与 task-80 的 TCAM 结论合并：image4 入口分类结果（TCAM/ingress filter）在 lport 完成后的 LAN-to-CPU 稳态路径未被消费，需要上板 dump/对比 stock 的 `rdpa_filter` 运行时表（本树 stock 还额外经 `profile_map_update_port_and_vid0` 更新 port+vid=0 hash ctx，`rdpa_filter_ex.c:302-315,339-341`，探针虽已写 hash ctx 但未走 stock 的 vlan/port 对象绑定链路）。

## 3. 关键文件与行号索引

- `port/xrdp/xrdp_m3_probe_main.c`：参数解析 `:2417-2453`，调用 `:6497`；ing_filter 写入与读回 `:2668-2698`；bridge hash profile `:2216-2217`；reason_tc `:2061-2077`；init_tables `:2080-2113`；ring34 配置常量 `:550-551`、ring 创建 `:2969-2990`、IRQ `:3281-3383`；ring4 线程打印 `:2033-2038`；diag `:5239-5259`；stage3 顺序 `:6335,6374,6391,6403`。
- `port/xrdp/gen-src/rdd/rdd_ingress_filter.c:34-101`（module init、vport→profile、profile_cfg、cpu_bypass）。
- `port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:6170-6244,6626-6636,8706,8524`；`port/xrdp/gen-src/rdd/rdd_runner_defs_auto.h:1002-1016,1082-1086,1113-1114`。
- `port/rdpa-core/rdd/rdd_init.c:1047-1064,1188-1195,1315-1337`；`port/rdpa-core/rdp_subsystem/data_path_init.c:1265-1267`；`port/rdpa-core/rdpa/rdpa_filter_ex.c:180-253,302-341`。
- 实测日志：`port/owrt-test/logs/p118-run-console.txt:43,45`（ring4 irq/ier=0x19）、`port/owrt-test/logs/p125-dmesg.txt:264-277`（ring4 创建/rx4 virq40/ier）、`port/owrt-test/logs/p124-run-console.txt:104`（旧 run ing_filter disabled，说明 p128 是首次实测）。

## 4. 结论与限制

- 就静态源码而言，p128 的 bit12→reason34→TC1→RXQ4→ring4 IRQ 链条**完整且正确**；没有发现 redirect 字段或额外 BPCM/vport 初始化缺口；profile=0、vport1..5、写入时序均正确。
- 唯一需从 p128 日志确认的硬前提：**必须带 ring34=1**（否则 reason34 落 RXQ0/ring0，而非 ring4），以及 `rb_enable=0x1000/rb_action=0x1000/cpu_bypass=0`。
- 截至本报告落盘（08:41），`board-p128.log` 仍在 CFE 载入 `k618p126.elf`，尚无 p128 insmod/RX# 可判读；阳性/阴性判据与最小下一改动如上。
