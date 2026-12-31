# t13/t14（CPU_RX_COPY）停摆分析（task-23）

范围：仅离线阅读源码、既有 stock/probe 日志，不访问开发板、不修改源码/ko/日志。路径均相对仓库根 `BGW320/`。

> **p89 修订提示（优先阅读 §8）**：lead 最新 stock 实测 `p89-stock-defflow-run2.txt:14-48` 显示 320 条 default flow context 全为 drop，但 stock 仍能正常回复 ARP（`p89-stock-test-arp2-summary.txt:12-41,43-44`）。因此“stock 靠 default flow action=host 走 q268”的猜测已被排除；下一版 probe 的最小改动改为先试 `def_flow=0`（§8.3），`flow_based_forward/forw_mode` 与 q268/t13/t14 只作为 q268 次级路径实验（§5）。

## 0. 结论摘要

1. **卡点在 q268 入队之后，不在 QM/q268 入口配置。** 探针里 ARP 已进 q268，q268 valid 231→351、DQM `pushed` 0xef→0x167，但 DQM `popped` 恒 0xa，`copy_pd[2/3]` 两槽 VALID 冻结在 1，VIQ28 credit 恒 20（`p87poke-after-arp.txt:22,32-33,43,62-63`；`p87poke-baseline.txt:11-35`）。stock 同地址配置与探针一致，但 stock 在流量下 `copy_pd` 有效位清零且内容逐快照变化，DQM `pushed==popped` 增长，VIQ28 credit 从 138→496→598→650、曾到 3016（`stock-copycredit-traffic.txt:18-35,43,52-59`；`p89-stock-qm-pre.txt:43-45`）。
2. **没有任何观测证明探针的 t13/t14 消费过 PD。** p87 的 `wake_req[0xD94/0xD5C]=ffffffff` 是把代码入口偏移当 RAM 地址读，无判读意义；RNR `wake=3` 只是 `CPU_WAKEUP_THREAD_NUM=3`，不是 t13/t14 已运行证据。core1 PC 在 0x044b08xx~0x044b0d94 只证明 runner 核在跑（`p86-pre.txt:322`；`p87poke-baseline.txt:35`）。
3. **`flow_based_forward` 不是 q256/q268 选择位。** host 源码中它只在 `rdd_ic_result_entry_compose()` 出现，是与 `forw_mode=flow` 同源的派生位（`rdd_ic_common.c:48-49`）；同一个 compose 中真正可见的队列相关派生量是 `tc_to_q`（`:45-46`）与 `pbit_to_q`（`:44`）。探针默认 `forw_mode=0(pkt)` 使 `tc_to_q=1, flow_based_forward=0`；vendor LAN 默认流路径强制 `forw_mode=1(flow)` 使 `tc_to_q=0, flow_based_forward=1`。这是一个真实语义缺口，但不能由 host 源码断言它单独决定 trap 进 q256/q268；p89 stock 默认流上下文全为 drop 且 t13/t14 正常排空，也排除了“必须把 def_flow 写成 action=host 才能成功”的解释（`p89-stock-defflow-run2.txt:14-15`；`rdd_ic_common.c:36-49,77-93`）。
4. **0x13f0 不是可写的开关/锁。** 3 个 word 是 runner 运行期信用表：0x13f4 与 VIQ28 credit 同步，0x13f8 的低 16 位大端为 `(credit-16) mod 4096`，0x13f0 观测恒 0；0x13fc 是紧随其后的 TASK_IDX，不是本表第 4 个词。p87 poke 0x13f0/0x13f4/0x13f8 后 VIQ28 仍 credit=20、DQM 仍不 pop，证伪“host 写该表可解锁”。（`rdd_runner_reg_dump_addrs.c:670-687,9732`；`rdd_data_structures_auto.h:3276-3289`；`p87poke-after-arp.txt:12-15,22-23`；`stock-copycredit-traffic.txt:28-34`）
5. **最可疑的是 t13/t14 之后的 host 配套闭环缺失，而不是 QM/VIQ 数值配置。** stock 比探针多出的、可能被 `CPU_RX_COPY` 消费链依赖的有：FEED_RCYCLE/TX_RCYCLE（ring17/18）+ recycle/feed kthread + feed ring16 IRQ、以及 ring3/4 数据环与映射；两者都尚未证明是直接原因。原建议先做 `forw_mode=flow` A/B（§5）；**p89 后先做零代码 `def_flow=0` 恢复 stock 默认 drop 流上下文（§8.3），再决定是否需要窄 TCAM 规则；`forw_mode=flow` 仅在继续修 q268 路径时作为次级单变量实验。**

---

## 1. A：`RDD_RULE_BASED_CONTEXT_ENTRY.flow_based_forward` 与 `forw_mode` 语义

### 1.1 枚举与来源

- `rdpa_forwarding_mode`：`pkt=0, flow=1`；`rdpa_qos_method`：`flow=0, pbit=1`（`port/rdpa-core/rdpa/rdpa_types.h:154-171`）。
- LAN 默认流配置路径 `port_def_flow_cntr_add()` 以 `dir=us` 调 `rdpa_map_to_rdd_classifier()`：`to_lan=(dir==us)?0:1`，`forw_mode=(dir==ds)?result->forw_mode:rdpa_forwarding_mode_flow`，即 us 默认流直接取 `flow`（`port/rdpa-core/rdpa/rdpa_port_ex.c:266-304`；`port/rdpa-core/rdpa/rdpa_ingress_class_ex.c:611-619`）。`port_attr_def_flow_read()` 回退值也设 `qos_method=flow, action=host, forw_mode=flow`（`rdpa_port_ex.c:600-632`）。
- 探针 `def_flow` 写入路径 `xrdp_m3_probe_main.c:1738-1743` 只设 `action=act`、`trap_reason=flow`、`policer=-1`、`cntr_id=cntr`，其余 memset 为 0：即 `forw_mode=0(pkt)`、`qos_method=0(flow)`、`priority=0`；`def_flow_action` 默认 2=host（`:161-167`）。

### 1.2 compose 实际算出的差异

`rdd_ic_result_entry_compose()`（`port/rdpa-core/rdd/rdd_ic_common.c:36-96`）：

```c
// 关键派生关系（行号为源码）
queue         = ctx->priority;                                      // :40
flow_or_port  = to_lan ? ctx->egress_port : ctx->tx_flow;          // :42
pbit_to_q     = (ctx->qos_method == rdpa_qos_method_pbit);          // :44
tc_to_q       = (ctx->forw_mode != rdpa_forwarding_mode_flow) &&    // :45-46
                (ctx->qos_method == rdpa_qos_method_flow);
flow_based_forward = (ctx->forw_mode == rdpa_forwarding_mode_flow); // :48-49
```

注意 `pbit_to_gem` 也在 :47，`action` 在 :77-93 决定 `no_fwd/no_fwd_action/trap_reason`：`action=forward→no_fwd=0`；`host→no_fwd=1,no_fwd_action=1,trap_reason=ctx->trap_reason`；`drop/none→no_fwd=1,no_fwd_action=0`。

| 输入/派生 | probe def_flow（当前） | vendor LAN 默认流配置（us） |
|---|---|---|
| `forw_mode` | 0 (`pkt`) | 1 (`flow`)（`ingress_class_ex.c:619`） |
| `qos_method` | 0 (`flow`) | 0 (`flow`) |
| `action` | 2 (`host`) | 2 (`host`)（`rdpa_port_ex.c:600-632`） |
| `pbit_to_q` | 0（qos!=pbit） | 0（同） |
| `tc_to_q` | **1**（pkt!=flow && qos==flow） | **0**（flow==flow 短路） |
| `flow_based_forward` | **0** | **1** |
| `queue` | `priority`（默认 0） | `priority`（由 result/profile/iptv 映射；非本函数因 `forw_mode` 变化，`:669,704-705`） |

`queue` 不随 `forw_mode` 变化；`pbit_to_q` 在 `qos_method=flow` 下两边都为 0；受影响的只有 `tc_to_q` 和 `flow_based_forward` 及 `flow_or_port`/其它由分类器结果带入的源字段。

### 1.3 `flow_based_forward` 在哪被消费？

- host 源码里这个字段只在 compose 和结构定义中出现；decompose 还写错了：`:116` 用 `ctx->forw_mode == 1` 而非 `context_entry.flow_based_forward`，所以 host 的 `rdd_rx_default_flow_context_get` 回读该位不可信（仅影响 host 回读，不影响写入的 DDR context）。
- 最接近的固件侧关联是 `rdd_actions_proj_init()` 给 image4 写两张动作指针表：`RDD_FLOW_BASED_ACTION_PTR_TABLE`（含 `action_*_flow_based` 等）与 `RDD_RULE_BASED_ACTION_PTR_TABLE`（含 `*_rule_based`）（`rdd_init.c:1400-1486`）。结合命名，`flow_based_forward` 更像是选择 flow-based/rule-based 动作处理表，而非直接写 QM 队列号；**但固件闭源，仓库无消费实现，这是推断而非证明**。
- 因此对“是否影响 trap 走 q256/q268”的严格回答：**host 侧可见的 compose 不直接用该位选 q256/q268；`forw_mode=flow` 的最确定效果是把 `tc_to_q` 从 1 改 0、`flow_based_forward` 从 0 改 1。** 探针当前已经能进 q268 且 DQM 入队，故 `forw_mode=pkt` 不是阻止入 q268 的闸门；它可能影响 runner 后续动作处理路径，但需实验判定。

### 1.4 与 p89 stock 默认流上下文的关系（避免错误推论）

- `rx_def_flow_context_t` 位于 host DDR：`rdd_rx_default_flow_init()` 分配 320×16B 并写 `RDD_RX_FLOW_CONTEXT_DDR_ADDR`，`rdd_rx_default_flow_cfg()` 通过 `rdd_tcam_ic_result_entry_compose()`→`rdd_ic_result_entry_compose()` 生成 16B 后拷到 DDR（`rdd_common.c:206-257`；`rdd_tcam_ic.c:1246-1251`；`rdd_common.h:99-102`）。p89 读 stock `g_rx_flow_context_ptr`（0x047f2000）的 320 条全为同一 raw `00000042 00000000 00fee081 00000000`（`p89-stock-defflow-run2.txt:14-48`），对应 drop/no_fwd_action=0/cntr=1039 INVALID。
- 但 stock 在相同默认上下文下，LAN trap 仍进 q268 且 t13/t14 正常消费（`stock-copycredit-traffic.txt:43,54-59`；`p89-stock-qm-pre.txt:43-45`）。所以 **“stock 的 def_flow 一定 action=host/forw_mode=flow 才成功”不成立**；stock 的实际 trap 路径不靠把所有默认流上下文写成 host。探针的 `def_flow=host` 配方可以保留用作让 LAN 包进 q268 的入口实验，但不能把它当作停摆根因。
- 真实且值得对齐的语义差异是 `forw_mode=flow`（vendor 默认流配置和 fallback 都如此）。最小改动：`xrdp_m3_probe_main.c:1741` 之后新增一行 `dctx.forw_mode = rdpa_forwarding_mode_flow;`（保持 `action=host/qos_method=flow/priority=0/policer=-1/cntr` 不变）。由于 `rdd_rx_default_flow_context_get` 的 :116 回读 bug，验证应直接读 DDR 16B raw，或在 dump 中直接打印 `dctx.forw_mode`/新加字段，不要相信 getter 的 `flow_based_forward`。

---

## 2. B：正常 host trap 路径与 t13/t14 两级消费

### 2.1 QM/队列/group/thread 对应表

| 路径 | QM 队列 | QM group | PD/update FIFO | rnr_task | runner 线程上下文 | 源码/观测 |
|---|---|---|---|---|---|---|
| normal CPU_RX | q256 | group3（start=end=256） | pd=0x1740, upd=0x1540 | 2 | t1（CPU_RX）+ t2（CPU_RX_UPDATE_FIFO） | `data_path_init.c:1546-1551,2154-2164`；`rdd_init.c:499-510`；`p87poke-baseline.txt:30` 原始 grp3=`00010201` |
| CPU_RX_COPY normal | q268 | group8（267..268） | pd=0x1480, upd=0x16c0 | 14 | t13（copy FIFO/credit）+ t14（copy update FIFO） | `data_path_init.c:2087-2098,2241-2264`；`rdd_init.c:569-580`；`p87poke-baseline.txt:29` grp8 raw=`00010e01` |
| CPU_RX_COPY exclusive | q267 | group8（同组） | 同上 | 14 | 同上 | `data_path_init.c:2095-2096,2253-2254`；`rdd_init.c:1016-1017` 使能 267/268 |

- QM group8 raw 解码：`start_queue=0x10b=267, end_queue=0x10c=268, pdfifo=0x1480 byte addr, upd=0x16c0 byte addr, bb_id=1, rnr_task=14, rnr_enable=1`（`p87poke-baseline.txt:29`；字段编码见 `xrdp_drv_qm_ag.c:241-324`；基线注释 `xrdp_drv_qm_ag.h:158-180`：`rnr_task` 是 “Runner Task number to be woken up when the update FIFO is written to”）。
- q268/deep config：`ddr_copy_disable=1`、`copy_dec=QM_COPY_DEC_HIGH`、`wred=CPU_RX`（`data_path_init.c:2087-2098`）；q268 ctx raw=0x00000f1d（stock/p85 一致，`p85-diag.txt:86` 等）。
- VIQ28 配置：`dispatcher_reorder_viq_init(..., target=(IMAGE_1_CPU_RX_COPY_DISPATCHER_CREDIT_TABLE_ADDRESS>>3) | (IMAGE_1_CPU_IF_1_CPU_RX_COPY_THREAD_NUMBER<<12), ..., DISP_REOR_VIQ_CPU_RX_COPY)`；即 target=0xd27e（0x13f0>>3=0x27e 且 thread13<<12），guaranteed=16、common_max_limit=0x2b1（`data_path_init.c:1546-1551`；`p87poke-baseline.txt:11` 观测）。

### 2.2 0x1480 由谁消费？两级如何分工（证据边界）

`rdd_init.c:569-580` 给两个 runner 线程的初始上下文：

```c
// CPU_RX_COPY_FIFO_READ: thread 13
w16 = ADDRESS_OF(image_1, cpu_rx_copy_wakeup_request) << 16;
w14 = IMAGE_1_CPU_RX_SCRATCHPAD_ADDRESS | (IMAGE_1_CPU_RX_PSRAM_GET_NEXT_SCRATCHPAD_ADDRESS << 16);
w12 = 0;
w11 = IMAGE_1_CPU_RX_COPY_PD_FIFO_TABLE_ADDRESS |
      (IMAGE_1_CPU_RX_COPY_DISPATCHER_CREDIT_TABLE_ADDRESS << 16);
// CPU_RX_COPY_UPDATE_FIFO_READ: thread 14
w16 = ADDRESS_OF(image_1, cpu_rx_copy_update_fifo_wakeup_request) << 16;
w12 = ((IMAGE_1_CPU_IF_1_CPU_RX_COPY_THREAD_NUMBER) << 4) + 9;
w11 = IMAGE_1_CPU_RX_COPY_UPDATE_FIFO_TABLE_ADDRESS;
```

（`rdd_init.c:569-580`；image1 基址地址表见 `rdd_init.c:569-580` 对应的 `IMAGE_1_*` 定义与 `rdd_runner_defs_auto.h`。）

- **thread13** 的 R11 同时指向 `0x1480` PD FIFO 与 `0x13f0` credit 表，R14 指向 scratchpad，R16 指向 `cpu_rx_copy_wakeup_request`；故在 host 可见上下文里 **t13 才是 0x1480 PD FIFO / 0x13f0 credit 表的直接关联线程**。
- **thread14** 的 R11 指向 `0x16c0` update FIFO；QM group8 的 `rnr_task=14`，QM 文档明确写 update FIFO 被写入时唤醒 rnr_task，所以 **group8 直接唤醒的是 t14**。t14 的 R12=`(13<<4)+9` 把 t13 线程号编码进寄存器，进一步支持二者是配对的两级；具体固件内部握手（谁 pop DQM、谁清 copy_pd VALID、谁写 credit）在 host C 中不存在，无法仅凭源码断言每一微操作归属。
- 结论：不能说“t14 消费 0x1480”或“t13 就是唯一 pop DQM 者”。可靠表述是：**group8 把 q267/q268 的 PD 放入 0x1480、update 放入 0x16c0；QM 唤醒 t14，t13 的上下文绑定 0x1480/0x13f0，二者共同构成 CPU_RX_COPY 固件消费链。**

### 2.3 CPU_RX_COPY_PD_FIFO_TABLE 描述符（0x1480，4×16B）

- 布局：4 entries × `RDD_PROCESSING_TX_DESCRIPTOR_DTS` 16B（`rdd_runner_reg_dump_addrs.c:740-747`；`rdd_data_structures_auto.h:3483-3496`）。`xrdp` 构建定义 `-DFIRMWARE_LITTLE_ENDIAN`（见 `port/xrdp/.xrdp_poc_stubs.o.cmd`），走 `rdd_data_structures_auto.h:278-386` 的 LE 字段顺序，**VALID 是 word0 bit31；但该表本身按大端 32-bit 存于 runner memory，`readl` raw 需先 `swab32` 再按结构解码**。生成宏 `RDD_PROCESSING_TX_DESCRIPTOR_VALID_READ`（`:388-391`）读 raw byte0 bit7，正对应大端存法的 valid 位。因此探针 diag 里 `raw_valid31` 判读会错，**要看的有效位是 raw word0 的 byte0 bit7（diag 的 `raw_valid7`）**。
- p87 两槽实际解码（8 word raw→swab32）：`copy_pd[2]` raw `00861085 3c404009 16000844 16004840` → swab `85108600 0940403c 44080016 40480016`：`valid=1, first_level_q=268, second_level_q=272, color=1, packet_length=60, bn_num=1, serial=37, union3/first=22, ingress_port/source_port=2, lan=1, target_mem_1=1, drop=0, buffer_number_0=22, payload_offset=18, abs=0, target_mem_0=1, agg_pd=0`；`copy_pd[3]` 同型（serial=21/source 不同）。（`p87poke-baseline.txt:21-22`；`xrdp_m3_probe_main.c` diag 的 raw 打印与字段定义 `rdd_data_structures_auto.h:276-386`）
- 该描述符只说明入队 PD 的队列层级/目标内存/长度/缓冲号；**没有 host C 消费者读取它**。host 只提供 mapping/ring 基础设施。t13 消费后把数据发往哪个 host 数据环、是否依赖 dispatcher/vport/队列表，host 源码不可见；只能从 stock 动态行为（`copy_pd` VALID 清零、payload 轮换、q268 valid=0、DQM pushed==popped）确认 stock 的 copy 链完整地消费并交付了这些 PD（`stock-copycredit-traffic.txt:43,54-59`；`p89-stock-qm-pre.txt:43-45`）。

### 2.4 credit 表 0x13f0：3 个 word 的语义（观测 + 源码边界）

- 表大小/位置：`CPU_RX_COPY_DISPATCHER_CREDIT_TABLE` @0x13f0，3×`RDD_BYTES_4_DTS`（`rdd_data_structures_auto.h:3276-3289`）；dump 描述写 count=4 是因为紧跟 `TASK_IDX_1` @0x13fc（`rdd_runner_reg_dump_addrs.c:670-678,680-687,9732`），**不是 3-word credit 表有第 4 个字段**。结构体没有任何 per-word 字段名，因此语义只能由运行态+VIQ28 关联推断。
- 动态 stock 证据（raw 为 `readl` 打印，大端硬件内存）：
  - `0x13f4`：`swab32(raw) == VIQ28 credit`。例：raw `14000000`→20；`8a000000`→138；`f0010000`→496；`56020000`→598；`8a020000`→650；`c80b0000`→3016（`stock-copycredit-traffic.txt:20-35`；`p87poke-baseline.txt:12`）。
  - `0x13f8`：低 16 位字节序翻转 == `(credit-16) mod 4096`。例：credit=6 时 raw `0000f60f` → low16 0xf60f → swab16=0x0ff6=4086；credit=20 时 raw `00000400` → swab16=0x0004=4；credit=496 时 raw `0000e001` → swab16=0x01e0=480；credit=650 时 raw `00007a02` → swab16=0x027a=634（`stock-copycredit-traffic.txt:29-35`；`p87poke-baseline.txt:12`）。
  - `0x13f0`：上述所有快照均为 0（`stock-copycredit-traffic.txt:36` 的静态字段说明；`p87poke-baseline.txt:12`）；0x13fc TASK_IDX 也恒 0（`stock-copycredit-traffic.txt` 静态说明；`p87poke-baseline.txt:12`）。
- 语义边界：`0x13f4` 与 VIQ28 credit 同步，`0x13f8` 跟踪 `credit-16`，说明这是**固件/硬件运行的信用计数/影子表**；credit 是 mod 4096 的自由运行（或返回信用）计数，不是“可用信用上限”。stock 早期 idle 读 6<16 且后续 138→650，探针恒 20（`stock-copycredit-traffic.txt:18-35`）。不要把 20 当固定锁值，也不要用 `0x13f4` 反推可用额度。
- p87 poke `0x13f0/0x13f4/0x13f8` 后，`p87poke-after-arp.txt:22-23` 显示 VIQ28 仍 `credit=20 lim=014042b1`、DQM `popped=0xa`、copy_pd 仍冻结；`p87poke-after-arp.txt:12-15` 仅说明被写入 SRAM 值保持，不能改变硬件当前 VIQ28 值。**结论：0x13f0 表不是 host 可直接解锁的控制寄存器；低 credit 是 t13/t14 未完成/未归还信用的结果，不是可 poke 的根因。**

---

## 3. C：t13/t14 停摆原因排序

### 3.1 p87poke 能/不能证明什么

能证明：
- runner core1 在跑：`p86-pre.txt:322` `pcs=0x044b081c->0x044b0d94`；`p87poke-baseline.txt:35` `pcs=0x00001e44->0x00000314`；RNR gctl/wake 非零、QM ISR bit10 在 stock 也置位（`p87poke-baseline.txt:35`；`stock-copycredit-traffic.txt:61`）。
- q268 PD FIFO 里有 2 个 VALID、60B 的 PD（§2.3），说明入口与入队均发生。

不能证明：
- 不能证明 t13/t14 被 dispatcher/QM 调度并消费过 PD。`wake_req[0xD94/0xD5C]` 是把 `rdd_runner_1_labels.h:1-35` 的**代码入口偏移标签**（`image_1_cpu_rx_copy_wakeup_request=0xD94`、`image_1_cpu_rx_copy_update_fifo_wakeup_request=0xD5C`）当成 RNR data memory 地址去读：`rdd_init.c:570,577` 把标签偏移 `<<16` 填入 R16（代码地址相关），而实际 runner code PC 是 `0x044b0000+offset`；`0x82220D94` 位于 RNR data memory，读得 `ffffffff` 与 wake 状态无关，不能作证。
- 不能把 RNR `wake=0x00000003` 当“t13/t14 被唤醒”：`RNR_REGS_CFG_CPU_WAKEUP_THREAD_NUM` 是 4-bit thread_num 字段（`XRDP_AG.h:3398-3406`），它只给一个线程号，不是事件位图/计数，也无法区分 t13/t14。
- core1 PC 落在 0x044b0d94 附近只说明固件在该代码区执行（可能与 copy 启动/处理代码共享区重叠），不能证明 QM group8→t13/t14 的数据交付已完成。

### 3.2 排序（按与“入队后不消费”证据的贴合度）

**P1（最高）：host 侧 CPU_RX_COPY 配套闭环缺失，导致固件在入队后无法完成 copy/回收，未见任何完成迹象。**
- 事实基础：stock 与 probe 的 QM group8、q267/q268、VIQ28 target/guaranteed、RNR thread13/14 上下文、DQM q268 cfga 一致（`host-init-diff.md:11-18`；`p87poke-baseline.txt:29`；`stock-copycredit-traffic.txt:52`）；但 stock 有 ring17/18+kthreads+feed16 IRQ 和 ring3/4 数据环，probe 只有 ring0(64)+feed16 且未接 feed IRQ（`host-init-diff.md:15-17,54,71-91`；`xrdp_m3_probe_main.c:1798-1927`）。
- 具体候选（内部仍无排序证据，统一归 P1）：
  1. **ring17 FEED_RCYCLE / ring18 TX_RCYCLE + recycle_sysb/feed_sysb kthreads**：stock 启用；probe 没有，导致 `0x1470/0x1670` 全 0（`img1-diff-stock-vs-p86.txt:38-39`；`host-init-diff.md:15-16`）。但 thread13/14 上下文不直接引用 `0x1470/0x1670`；它们不是 t13/t14 的唤醒源，因此若依赖，只能是固件 copy/回收时隐式使用该 host 环。**缺 Linux kthread 本身不会使固件线程无法被调度**；缺环或描述符可能使 copy 输出/回收挂住。
  2. **ring3/4 数据环 + 对应 RXQ/TC/vport 映射**：stock 用 q3/q4（size 256）并绑定 host 对象；probe 用 ring0（size 64）、所有 reason→TC0→RXQ0、vport→obj0（`host-init-diff.md:17`；`xrdp_m3_probe_main.c:1518-1542,1886-1927`）。probe ring0 已收到 2 个普通 trap 包，说明普通 CPU_RX 路通；但 CPU_RX_COPY 的交付目标是否硬依赖 ring3/4 未知，**这是 host-init-diff 里尚未排除的 ring 差异**。
- 为什么列 P1：Q268 入队/VIQ28 配置都正确且与 stock binary 对齐，故障表现是“入队发生、出队/完成不发生”；stock 唯二不同且能影响完成闭环的是 host 数据/回收环子系统（`host-init-diff.md` §3.2/3.5）。

**P2：`forw_mode=0(pkt)`/flow context 语义不匹配（真实差异，但证据不足以定为 sole root cause）。**
- `forw_mode=flow` 是对齐 vendor 端口默认流路径的一字段修正；它改变 `tc_to_q` 与 `flow_based_forward`。但探针已把包送入 q268，说明入口选择没被它阻断；stock 默认 DDR contexts 全 drop 却照常 drain，说明 copy 链不依赖“def_flow 必须 host”。故它最多影响 q268 后续动作路径，需 E1 A/B 判定；若 E1 无效，不应继续围绕它加配置。

**P3：RDD 系统级 attr 漏写（可复现，但作用路径较弱）。**
- stock `system_post_init_ex` 在默认 `ip_class_method=FC` 下写 `FULL_FLOW_CACHE_MODE=1`，随后写 `FORCE_DSCP=0`、`CPU_REDIRECT_MODE=NONE`、`rdd_rate_limit_overhead_cfg(0)`；probe `ffc=0` 且无这些调用（`rdpa-core/rdpa/rdpa_system.c:306,313,317,321,325`；`rdpa-system_ex.c:135-158,270-318`；`bcm_rdpa_mw_sys_init.c:686,727,748-754`；`host-init-diff.md:11-14`）。
- 其中 FORCE_DSCP/REDIRECT_MODE 默认值即 0/NONE，overhead=0 也为默认 0；真正非默认差异是 FFC=1。它影响 flow-cache 快速路径，但探针已把包送入 q268 并形成入队；没有 host 源码表明 FFC 控制 runner t13/t14 的 pop 条件。故列 P3，用既有 `ffc=1` 参数即可低成本证伪。

**P4（低/可基本排除）：`data_path_init_fiber(MAC_TYPE_GPON)` 未调用。**
- stock 在 GPON 上调用，probe 不调用；但该函数只做 `rdd_mac_type_cfg`、BBH RX/TX PON init、dispatcher wantype、QM wantype 和 PON US TM 配置（`rdpa-core/rdp_subsystem/data_path_init.c:2347-2416`；`rdpa/rdpa_system_ex.c:320-336`；`host-init-diff.md:18,50`）。它不写 QM group8/q268 或 thread13/14 上下文；在缺少“PON 表参与 LAN host copy”证据前列为确认项而非首选。

**已排除/不要当根因的项：**
- `q268 ddr_copy_disable=1`：stock 同样为 1（`data_path_init.c:2087-2098`；`p85-diag.txt:86`；stock diag87）。
- ISR bit10：stock 也置位（`stock-copycredit-traffic.txt:61`；`p87poke-baseline.txt:35`）。
- q268 DQM cfga 差异：旧比较是读错地址（probe@0x4180 为 0x00606480，stock `stock-copycredit-traffic.txt:52` 同一块 `00400003 00606480 80000000`）；p87 的 @0x4180 也相同（`p87poke-baseline.txt:34`）。
- host 直接控制 0x13f0/0x13f4/0x13f8：host binary 反汇编与源码只在 VIQ28 target/thread13 w11 中引用地址，不写值；p87 poke 无效（`host-init-diff.md:16,19-21`；`p87poke-after-arp.txt:12-15,22-23`）。
- `target_mem`、pbuf/FPM/headroom、clock auto_gate 值：stock/probe 一致或无额外 host 配置（`host-init-diff.md:20,73-79`）。
- `0x15f0/0x1678/0x13ec/0x15f8` 等 scratch/状态：无 host 写入者，stock 快照也漂移，非配置缺漏（`host-init-diff.md:13-14,79-82`）。
- `0x1470/0x1670=0` 单独作为“t13/t14 一定卡死”的证明：这两个是 recycle ring 表，thread13/14 上下文不引用它们；只能作为配套缺失的线索，不能单独定因（`host-init-diff.md:80-83`）。

### 3.3 ring17/18 或 Linux kthread 是否必需？

- 就 t13/t14 的**调度/唤醒**而言：不需要 Linux kthread。t13/t14 是 runner image1 固件线程，由 `data_path_init→...→rdd_init` 写上下文并经 QM/dispatcher 硬件唤醒；`qm_rnr_group_cfg.rnr_task=14` 直接唤醒固件 t14（`rdd_init.c:569-580`；`xrdp_drv_qm_ag.h:158-180`；`data_path_init.c:2254-2257`）。因此加 Linux `feed_sysb/recycle_sysb` 线程不是让 t13/t14 获得调度权的必要条件。
- 就**copy 完成闭环**而言：ring17/18 与 kthread 可能必需，但当前证据只到“stock 有、probe 无、缺失是真实 host 差异”，未证明固件 copy 一定向它们写描述符或等其回收。`0x1470/0x1670` 探针全 0 是未创建环的必然结果；thread13/14 不引用这两个地址（`host-init-diff.md:80-83`）。因此列入 P1 待实验，不作为已证必需项。
- 最小验证顺序应是：先排除 §5 的 E1/E2（低风险、单变量），再决定是否必须补建这些 host 环/kthread；在没有正向实验前不要同时引入 ring3/4 与 ring17/18，否则无法归因。

---

## 4. 既有证据补充：stock 0x13f0 动态语义与 copy 链

- `stock-copycredit-traffic.txt:18-35` 同一 stock 启动、多个时刻：credit 6→138→496→598→650；`0x13f4` 每次均与 VOQ28/VIQ28 credit 一致（`swab32`）；`0x13f8` 低16位对应 `credit-16 mod 4096`；`0x13f0` 始终 0；同文件 :43 记录 copy PD 2/3 每快照内容不同且 word0=0（VALID=0），表明 t13/t14 在持续消费；:54-59 DQM pushed==popped（idle 8328/8328，traffic2 9535/9535），q268 valid/drop=0/0。
- 早期 `oracle-peek2-img1-full.txt:12`：credit=3016，`0x13f4` 对应 0xbc8，`0x13f8` 对应 3000=3016-16；再次印证 12-bit 模 4096 与 -16 偏移。
- 探针 `p88-unicast-summary.txt`：ARP+单播/30并发后，q268 valid/drop 增加、DQM pushed 0x128，但 ring0/IRQ36 RXCOUNT 保持 2 不变（普通 CPU_RX 的 2 个 trap）；`p87poke-after-arp.txt` 显示这期间 DQM popped 恒 0xa、copy_pd 冻结。即流量确实进 q268，copy 链没有排空，普通 ring0 路径与 copy 路径可区分。

---

## 5. D：建议的 1–2 个最小上板实验（含参数与读点）

> 说明：以下实验由主代理/有板权限者执行；本子代理未上板、未改源码。所有 raw 读点均在 RNR data memory（image1 raw 需注意大端存储），不要 poke 0x13f0/0x13f4/0x13f8/0x13fc、0x1470/0x1670、0x1480、0x16c0 或改 q268 ddr_copy_disable。

> **p89 后更新**：若目标是恢复 stock LAN ARP/ICMP 最小收包，先执行 §8.3 的零代码 `def_flow=0`；不要把本节 E1 当首选。E1/E2 仍是 q268/CPU_RX_COPY 路径的诊断实验。

### 实验 E1（q268 路径的次级单变量代码 A/B）：只把 def_flow 上下文 `forw_mode` 设为 flow

**改动**：仅在 `port/xrdp/xrdp_m3_probe_main.c:1742`（`dctx.policer = -1;` / `dctx.cntr_id = cntr;` 一带、`rdd_rx_default_flow_cfg()` 之前）加：
```c
dctx.forw_mode = rdpa_forwarding_mode_flow;
```
不改 `def_flow_action=2(host)`、`qos_method(flow)`、`priority(0)`、`trap_reason(flow)`、policer/cntr，也不动 QM/q268/VIQ28。为对照，保持对照镜像与修改镜像使用同一套既有已验证 stage3 参数：

- 实验组：`stage=3 enable_writes=1 def_flow=1 def_flow_action=2 ffc=0 clock_gate_off=1 diag=1 feed_entries=16`（沿用 p85/p87 的参数；如现场脚本参数不同，以能复现 p87 的同一套为准）。对照组：原始 ko 同参数（p87 基线）。
- 触发：与 p88 相同——链路 up 后制造 ARP + 1 个单播 ping（或 30 并发），持续约 30s，确保至少 100+ 包进入 q268。
- 读点（均在触发前、触发后 5s/30s 各读一次）：
  - probe 现有 diag：`QM q268 valid/drop`、`DQM global tokens/pushed/popped`、`dis viq28 credit/qsize/lim`、`RNR core1mem 13e0-13fc`、`copy_pd[0..3]`、`ring0 RXCOUNT`/`/proc/interrupts` GIC 36。
  - raw peek 建议：`pa=0x82220000 off=0x13f0 words=4`（credit 表）；`off=0x1480 words=16`（copy_pd 4×16B）；`off=0x16c0 words=8`（update FIFO）；`pa=0x82180000 off=0x64 words=3`（tokens/pushed/popped）；`pa=0x82180000 off=0xc30 words=1`（q268 ctx）。
  - 同时读 DDR default flow context 16B raw（若探针导出 `g_rx_flow_context_ptr` 物理地址；stock 为 0x47f2000）确认 `forw_mode` 置位后 `tc_to_q/flow_based_forward` 位变化；**不要**用 `rdd_rx_default_flow_context_get()` 的 `flow_based_forward` 回读（`:116` bug）。
  - copy PD VALID 判定：raw word0 byte0 bit7（大端存法；raw 读后必须 swab32 解码），不要看 word0 bit31。
- 判定：
  - **阳性/有希望**：DQM popped 开始增长并接近 pushed；copy_pd VALID 清零且 payload 更新（同 stock `stock-copycredit-traffic.txt:43`）；VIQ28 credit 离开 20 并按 4096 取模变化；q268 valid 回到较低/0；ring0 收到更多包/或 stock 对应 ring 有输出。
  - **阴性**：所有点与 p87 相同（popped 恒 0xa、credit 恒 20、copy_pd 冻结）。则 `forw_mode` 是必要语义修正但非充分根因，保留该修正（与 vendor 一致）转 E2；**不要**据此继续改 0x13f0 或 q268 配置。

### 实验 E2（主机配套隔离；优先级低于 E1；两个可逆小步，只测一个变量）

目的：判定 stock 有、probe 无的 host 配套闭环是否是 CPU_RX_COPY 不完成的原因。为避免把多个差异混在一起，按以下顺序，E2a 阴性才做 E2b；E1 的 `forw_mode` 修正可带入或保持原始均可，但两 arm 必须相同。

**E2a（先测回收环闭环，保持 ring0 不变）**：在 probe 的 host 侧补建 stock 的 FEED_RCYCLE q17 / TX_RCYCLE q18 及 `recycle_sysb`/`feed_sysb`（或等价的最小回收处理）与 feed ring16 的 IRQ 接入，参照 stock `rdpa_core/rdpa/rdpa_cpu_ex.c:405-489,507-611,614-630` 与 `host-init-diff.md:15-16,71-83`。ring 描述符大小按 stock 记录（q17/q18 size 16384），并把 `0x1470/0x1670` 对应表写为非零；先不改 ring0/3/4 映射。
- 参数：沿用 E1 的 stage3 参数（若 E1 修正有效则带 `forw_mode=flow`）。
- 读点：E1 全部读点 + `0x82221470`（image1+0x1470 首 4 字）/`0x82221670`（中断计数表）确认非 0；观察 `0x16c0`（update FIFO）与 `0x1480` copy_pd 是否开始被消费、DQM popped/credit 是否变化。
- 判定：若 copy_pd 开始清零/轮换、popped 增长，则支持“回收环/缓冲闭环缺失”是直接原因；若全不变，则排除“仅缺 q17/q18/kthread 导致 t13/t14 不能启动”。

**E2b（若 E2a 阴性；只测数据环拓扑）**：按 stock 将 host 数据环改为 q3/q4（size 256，LOW→TC0→q3，HIGH→TC1→q4）并建立相应 reason→TC、TC→RXQ、vport→obj 表和中断/回收，仅替换 probe 的 ring0 拓扑（参考 `host-init-diff.md:17,89-91` 及 `port/owrt-test/logs/board-p57.log:1288-1296,1313-1334`；`xrdp_m3_probe_main.c:1518-1542,1886-1927` 的现有表写点）。
- 读点同 E1，另读 `TC_TO_RXQ`、`REASON_TO_TC`、`VPORT_TO_CPU_OBJ` 映射，及 q3/q4 的 RXCOUNT/中断。
- 判定：若 q268 开始 drain 且 copy_pd 清零，支持 copy 路径依赖 host 数据环拓扑/映射；若仍冻结，则配套环不是主因，需转向 runner 内部调度/固件状态（并可用 `ffc=1`、feed16 IRQ 等低风险参数做补充排除）。

### 不建议浪费板时的动作（已证伪或低信息量）

- 不再改/ poke `0x13f0、0x13f4、0x13f8、0x13fc` 求解锁（p87 poke 无效；它们不是 host 控制开关）。
- 不再改 `q268 ddr_copy_disable`（stock 相同=1）、不改 QM group8/VIQ28 配置字（binary 与 stock 一致）。
- 不用 ISR bit10 做目标（stock 也有）。
- 不在未证明前把 ring3/4、q17/18、ffc 三项一起加载；一次只增加一个变量。
- 若只做一项且 E1 阴性，`ffc=1` 是零代码的附加证伪项（现有参数，`ffc=0` 是 p85 默认；stock FC=1，`host-init-diff.md:11-14`），但按证据应排在 E1/E2a/E2b 之后，不应替代 host 环隔离。

---

## 6. 关键引用索引

- 语义/compose：`port/rdpa-core/rdd/rdd_ic_common.c:36-49,77-93,98-140`；`rdd_data_structures_auto.h:10287-10484`；`rdpa-core/rdpa/rdpa_ingress_class_ex.c:606-712`；`rdpa/rdpa_types.h:154-171`；`rdpa/rdpa_port_ex.c:266-304,600-632`。
- 队列/group/thread/credit：`port/rdpa-core/rdp_subsystem/data_path_init.c:1546-1551,2087-2098,2154-2164,2241-2264`；`port/rdpa-core/rdd/rdd_init.c:569-580,1016-1017`；`port/rdpa-core/rdp_subsystem/xrdp_drv_qm_ag.c:241-324`；`xrdp_drv_qm_ag.h:158-180`；`port/rdpa-core/rdd/rdd_runner_1_labels.h:1-35`；`rdd_runner_reg_dump_addrs.c:670-687,740-747,910-917,950-957,9732`；`rdd_data_structures_auto.h:276-391,1451-1482,3276-3289,3483-3496`。
- 关键日志：`port/owrt-test/logs/p86-pre.txt:130,138,322`；`p87poke-baseline.txt:11-35`；`p87poke-after-arp.txt:12-15,22-23,32-33,43,62-63`；`stock-copycredit-traffic.txt:18-35,43,51-61`；`p88-unicast-summary.txt`；`p89-stock-defflow-run2.txt:14-48`；`p89-stock-qm-pre.txt:43-45`；`p89-stock-defflow2-raw.txt`；`port/xrdp/analysis/host-init-diff.md:11-21,50,71-91`；`port/xrdp/analysis/rxcopy-analysis.md`。

## 7. 未决与不确定性（不得当成已证事实）

- 固件 `t13/t14` 内部到底先由谁 pop DQM、何时清 copy_pd VALID、credit 是返回计数还是可用信用，仓库无闭源实现；§2.2/§2.4 的线程分工基于 host 上下文绑定与 QM 文档，不是逐指令证明。
- `flow_based_forward` 与 image4 flow/rule action 表的对应关系是命名/结构推断，缺少固件消费代码；E1 的意义是把它降为可测单变量。
- ring17/18 与 kthreads 对 CPU_RX_COPY 的因果依赖尚未验证；本报告只给出“stock 有、probe 无”的真实差异和可逆实验。
- stock 的 0x13f8 精确固件定义（为什么恰好是 credit-16）未在结构体字段中声明；本报告只记录多时点一致的观测关系。

---

## 8. p89 最新实测后的修订（优先于 §1、§5 中相关旧推断）

### 8.1 stock 默认 flow context 全 drop 仍能回复 ARP 的机理

- **实测事实**：stock 的 320 条 `RDD_RX_DEFAULT_FLOW_CONTEXT` 全为 drop（`p89-stock-defflow-run2.txt:14-48`），但 eth4 上 ARP 仍成功：`p89-stock-test-arp2-summary.txt:12-41` 发出 16 次 ARP 请求，`:43-44` 收到 14 个 reply（对端 MAC `20-78-52-C9-7D-3C`）且 `NEIGHBOR_HIT=True`、`PKTMON_HIT=True`；同时 `p89-stock-eth4-stats-pre.txt:7-15`→`p89-stock-eth4-stats-post.txt:6-10` 显示 eth4 `rx_packets 43212→43273`、`tx_packets 42451→42479`、`multicast 594→623`。（对照：配置 IP 前的 `p89-stock-test-arp-summary.txt:28-29` 为 0 replies。）这直接排除“stock LAN ARP 靠 default flow context 的 `action=host` 才 trap”的猜测。
- **路径拆解（源码可证部分）**：
  1. **default flow context 自身**：`rdd_rx_default_flow_init()` 把 320 条全初始化为 action=drop、`cntr_id=INVALID(1039)`、policer=-1（`rdd_common.c:206-232`），之后 `rdd_rx_default_flow_cfg()` 才逐 flow 覆盖（`:234-257`）；其结果由 `rdd_tcam_ic_result_entry_compose()`（`rdd_tcam_ic.c:1246-1251`）→`rdd_ic_result_entry_compose()`（`rdd_ic_common.c:36-96`）生成。stock 全 drop 说明 ARP 的 trap **不是由这 320 条 default flow 的 action 产生**。
  2. **L2 vport/bridge SA/DA lookup**：`rdd_bridge_ports_init()` 对所有 vport 默认写 `sa_lookup_en=1, da_lookup_en=1, sa_lookup_miss_action=ACTION_TRAP, da_lookup_miss_action=ACTION_TRAP, bridge_and_vlan_lookup_method=0`（`rdd_bridge.c:91-111`）；port/VLAN 用户配置经 `rdpa_port_ex.c:658-678`、`rdpa_vlan_ex.c:180-200` 更新 vport；probe 也显式把 vport 1..5 设为 SA/DA lookup enable + miss trap（`xrdp_m3_probe_main.c:1759-1783`），且 `bridge_hash` 默认开启（`:221-224`），并在 `xrdp_m3_add_vport_bridge_hash()` 写 `HASH_TABLE_BRIDGE_AND_VLAN_LKP`（`:1621-1675`）。ARP 是 ethertype 0x0806 的广播/未知对端 L2 帧，因此 **vport/bridge lookup miss 的默认 `ACTION_TRAP` 是 stock/probe 都具备、且不依赖 default flow action 的候选 trap 途径**。
  3. **ingress_class TCAM 规则**：`rdpa_ingress_class_ex.c:104-116` 也通过 `rdd_tcam_ic_result_entry_compose()` 写同一 16B rule-based 结果格式；stock 可能另有窄 TCAM 规则命中 ARP，而 probe 未配置 `ingress_class` TCAM 规则。p89 仅 dump 了 default flow contexts，不能排除此路；需在 `def_flow=0` 阴性后检查 stock 是否已有 ingress_class/TCAM 规则。
  4. **IP class / NATC flow cache 不适用于 ARP**：`rdd_ip_class.c:39-45` 把 `rdpa_fc_act_forward` 映射为 `ACTION_ID_TRAP`；`rdd_ip_class.c:132-...` 的 `rdd_ip_class_result_entry_compose()` 写的是 `RDD_FLOW_CACHE_CONTEXT_ENTRY_DTS`（含 `flow_cache_context.to_lan/actions_vector/fwd_action/cpu_reason/service_queue/qos_mapping_mode/queue=traffic_class/tx_flow`），由 `rdpa_ip_class_ex.c:338,423` 写 NATC flow table。它是与 rule-based 不同的另一套结果格式，且 ARP（0x0806）不是 IP 包，故 ARP 不走该路径。
- **`to_lan` / `flow_based_forward` / `tc_to_q` 与 trap 目标队列的关系**：
  - `to_lan` 是方向/去向标志：compose 里取 `to_lan`，并据此令 `flow_or_port = to_lan ? egress_port : tx_flow`（`rdd_ic_common.c:41-42`；decompose 对称 `:106-109`）；它**不是** CPU trap 队列位。
  - `tc_to_q = (forw_mode != flow) && (qos_method == flow)`（`:45-46`），`flow_based_forward = (forw_mode == flow)`（`:48-49`）。两者都是 rule-based 结果字中的派生 bool；全仓 host C 中 `flow_based_forward` 只出现在结构体/上述 compose/action pointer 表（`rdd_init.c:1400-1486`）命名，**没有 host consumer**。`TC_TO_QUEUE_TABLE` 虽存在（`rdd_qos_mapper.c:61-195`、`rdd_runner_defs_auto.h:974-978`），但 host 并无从 `tc_to_q/flow_based_forward` 直连 QM q256/q268 的编码。
  - `action=host` 分支只设置 `no_fwd=1, no_fwd_action=1, trap_reason=ctx->trap_reason`（`rdd_ic_common.c:77-93`）；compose 的 `queue=ctx->priority`（`:40`）是转发队列，不是 CPU trap 的 QM 队列。
  - **决定 q256 vs q268 的是 runner 固件中该 trap 路径的 handler，不是 host 表的某个位。** 全仓 host 对 `QM_QUEUE_CPU_RX=256` / `CPU_RX_COPY_EXCLUSIVE=267` / `CPU_RX_COPY_NORMAL=268` 的引用只在枚举、`data_path_init.c` 的 QM 配置/使能和 `rdd_init.c:1016-1017` 的 queue enable，TCAM/flow compose 不写这些 QM 队列号。
- **为什么 probe `def_flow=host` 会进 q268**：probe 人为把 5 条 LAN default flow 的 action 设为 host（`xrdp_m3_probe_main.c:1738-1755`），固件走到该 rule-based host-trap handler 时选择 q268/CPU_RX_COPY（`p87poke-baseline.txt:21-22,31,43,63`；`p87poke-after-arp.txt:43`）；stock 不走这条人为路径，因此**不能用 probe q268 冻结来断言 stock ARP 必走 q268**。但“进入该 handler 后会进 q268”已被 probe 观察证明。

### 8.2 stock ARP 实际走 q256 还是 q268？——当前证据不足，待补测

- 现有证据不能给出确定队列：
  - `p89-stock-dqm-q256q268.txt:9-24` 仅记录 **idle** 时 q256(+4000) 与 q268(+4180) 两个 DQM block 独立存在（q256 word0/1=`00400003 00606000`，tokens `80dc8800/80e48800`；q268=`00400003 00606480`，tokens `80dc0800/80e40800`），**没有 ARP 前后的逐队列 token 对**。
  - `p89-stock-qmsample-arp.txt:1-7` 只有命令和空的 `__BGW_BEGIN__/__BGW_END__`，没有采到任何 `xrdp_qmsample` 输出；idle 版 `p89-stock-qmsample-idle.txt:9-11` 也只证明全局 DQM `push/pop` 与 token 在涨，不区分 q256/q268。
  - `p89-stock-qm-pre.txt:43` 和 `p79-diag-after-arp4.txt:85,89,91,93`：前者全局 DQM 计数无队列归属；后者是 probe，不是 stock。`p79-cgfix-irq.txt:45-46` 的 ring0 RX#1/#2 是 reason=16 的 LLDP/IPv4 multicast（`01:80:c2:00:00:00`/`01:00:5e:00:00:fb`），不是 ARP，不能当作 vport trap→q256 的证据。
- **倾向性判断（假设，不是已证）**：既然 stock ARP 成功时 default flow 全 drop，而 probe 的 q268 路径由 default flow action=host 精确触发，stock ARP 更可能走 **正常 CPU_RX（q256 一侧）或 L2/vport miss trap 的普通 CPU trap 队列**，而不是 `CPU_RX_COPY` q268。仍需通过 stock 隔离 ARP 的逐队列实测确认；若 stock 另有 ingress_class TCAM 规则也可能路由到其它队列。

### 8.3 下一版 probe 最小修改（取代 §5 中 E1 作为首选）

**第 0 步（零代码，优先；用于对齐 stock 默认状态）**：保持能复现 p87 的同一套 boot 参数，只把 `def_flow` 从 1 改为 0：
```
stage=3 enable_writes=1 def_flow=0 def_flow_action=2 ffc=0 clock_gate_off=1 diag=1 feed_entries=16
```
此时 probe 不再把 5 条 LAN default flow 覆写为 host，320 条 default context 与 stock 一样全为 drop（`xrdp_m3_probe_main.c:1738-1755`；`rdd_common.c:206-232`）。触发 ARP request + 1 个单播 ping / 30s，读：
- ring0 RXCOUNT/IRQ36 与 ring buffer 内容，看 ARP/ICMP 是否上送 CPU（探针现有 diag；`p87poke-baseline.txt:10-35` 同组读点）；
- 逐队列 DQM：q256 block `0x82180000+0x4000`（token 读 +0x10/+0x18）与 q268 block `+0x4180`（+0x10/+0x18），QM ctx `0x82180c00`/`0x82180c30`，另读 q268 copy_pd@0x82181480 与 global DQM `0x82180064`；
- vport/bridge hash 是否建立：`bridge_hash=1` 默认值（`:221-224`）和 `xrdp_m3_add_vport_bridge_hash()` 写入结果（`:1621-1675`），以及 `RX_FLOW[289]→vport2`（`xrdp_m3_flow_maps` `:1550-1560`）。
判定：
- **def_flow=0 下 ARP/单播能上 ring0** ⇒ 最小 LAN RX 路径不依赖 default flow action=host，也不需要 q268/CPU_RX_COPY/t13/t14；后续按 ring0/L2 trap 方向实现即可，§5 的 q268 实验降级。
- **def_flow=0 下无任何 trap** ⇒ 再进入第 1 步，不要回退到 blanket `def_flow=1`（那会把 320 条 flow 全写 host 并进入 q268，是合成路径）。

**第 1 步（仅在第 0 步阴性时；单条窄 TCAM 规则）**：通过 `rdpa_ingress_class`（`rdpa_ingress_class_ex.c:104-116`）添加一条只匹配 ARP（ethertype 0x0806）或对应入端/vport 的规则，结果仍用 `rdd_tcam_ic_result_entry_compose()` 生成，action=host/CPU trap；同时确认 vport2 的 bridge hash entry（vid0）与 SA/DA lookup miss trap 已生效。避免 blanket default flow=host；不需要先建完整 IP class/NATC flow cache（ARP 非 IP，见 §8.1）。

**第 2 步（仅当目标改成修 q268/CPU_RX_COPY 时）**：再考虑 §5 的 `forw_mode=flow` 单变量 A/B；它是对齐 vendor LAN 默认流语义的修正，但不是先恢复 LAN ARP 的最小改动。

### 8.4 对 §3 停摆排序的影响

- 若目标是 stock 同等 LAN 最小有线收发（ARP/ICMP），q268/t13/t14 的冻结在 stock 上并未阻止 ARP 成功（stock default flow 全 drop），说明 q268 不是 LAN trap 的必经入口；不应继续围绕 t13/t14 调参、poke 0x13f0 或重建 ring17/18 作为第一步。先做 §8.3 第 0 步分流：如果 `def_flow=0` 就能收 ring0，则 t13/t14 停摆只影响 `CPU_RX_COPY` 复制类功能，不属于最小 LAN 消防收包的 blocker。
- 若 `def_flow=0` 也收不到 ring0，再用 §8.3 第 1 步（窄 TCAM）验证；仍失败才回到“host 配套闭环/runner 副本路径”排查（§5 E2）。此前 §3 的排序（host 配套闭环 > 0x13f0 > ISR bit10）在 q268 路径内部仍成立，但不先于上述 LAN 路径分流。
