# t13 0xE68 停点解码与 p136 验证方案（task-99）

- 日期：2026-12-26
- 范围：只读分析；未改源码/ko/板子。
- 目标固件：`port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c`（sha256 `222720bc494c8ea2d049a22dc2491cd10c770762377f80ebb1bf54683dc686d4`，8192 words，word 地址 = index×4）
- 关联任务：task-99 / m7-t13-E68（m04552）；前置 task-94（p134 trace 解码）与 task-96。

---

## 0. 结论摘要（先看这里）

### 0.1 已由 stock 实机 trace 证实的事实（p135stock）

`port/owrt-test/logs/p135stock-trace-dmesg.txt`（sha256 `ba9ad967e70261ba6f08c0fcb843e5640eec99644acc6211f372a9402d5f330d`，L4-L36）是 stock 全量栈运行时用 `driver/rnr_regs` 开启 RNR_1 task13 profiling trace 后、在 ARP/ICMP burst 期间抓到的原始 `driver drv_shell dt RNR_1 0` 输出：

- 每轮严格交替两条 scheduler 事件 + 两条 CS 事件：
  - `Sheduler: FW`（L5 等）→ 14 ticks 后 `CS idle->active CPU_IF_1_CPU_RX_COPY 0x0d94`（L6 等）
  - `Sheduler: DMA RD`（L7 等）→ 14 ticks 后 `CS idle->active CPU_IF_1_CPU_RX_COPY 0x0e68`（L8 等）
- 文件共 **8 个完整周期**（16 条 scheduler + 16 条 CS = 32 条 trace，L5-L36），时间戳单位为 32 ns（`Timestamp [32ns]`）：

| 周期 | FW ts | D94 ts | DMA RD ts | E68 ts | D94→E68 (ticks) |
|---|---:|---:|---:|---:|---:|
| 1 | 3325 | 3339 | 3655 | 3669 | 330 |
| 2 | 5713 | 5727 | 6043 | 6057 | 330 |
| 3 | 7759 | 7773 | 8089 | 8103 | 330 |
| 4 | 8591 | 8605 | 8921 | 8935 | 330 |
| 5 | 9871 | 9885 | 10205 | 10219 | 334 |
| 6 | 13459 | 13473 | 13789 | 13803 | 330 |
| 7 | 13839 | 13853 | 14171 | 14185 | 332 |
| 8 | 16911 | 16925 | 17241 | 17255 | 330 |

- FW→D94 与 DMA RD→E68 的调度延迟 **恒为 14 ticks（14×32ns = 448 ns）**。
- D94→E68 间隔约 **330–334 ticks（约 10.6 µs）**；probe p134/p134b 中观察到的两次 D94→E68 约 **291/293 ticks（约 9.3–9.4 µs）**（见 `port/xrdp/analysis/p134-trace-decode.md` §3），量级一致。
- 说明：lead 消息中写“×10”，但本文件实际可数到 16 条 scheduler 事件 / 16 条 CS 事件 = **8 个完整周期**；若另有包含 10 周期的日志，以实际文件为准。
- 该 trace 的配置（`port/owrt-test/logs/p135stock-rnr-setup.txt`，sha256 `5b9090d24de938136aecc8927826e43a0d54cd99c3c29aae5e275ab1b32f69a4`，L1583/L1602/L1622-L1629/L1706-L1709）：`trace_config RNR_1 1 1 0 0 13 0 0 0`（wrap=1、single-task mode=1、disable_idle_in=0、disable_wakeup_log=0、trace_task=13、reset=0、clear_overrun=0、第8参=0），并 `general_config_profiling_config RNR_QUAD_0 0 1 1 1 1` 开 core0..3。
- 同窗口 host 抓包（`p135stock-host-capture-console.txt`，sha256 `e7f4a7889f2b02448c0a4a7b7ec53af013028ab28a2cdd48850e94727bb14729`，L9-L14）：ARP 请求 33、设备回 ARP 15、host ICMP req 10；说明 8 个周期内 stock q268/t13 在持续处理并回包。
- **结论 1**：在 stock 正常工作路径中，t13 的每次业务循环 = `FW` 唤醒到 D94 → 运行到/等待 **DMA RD** → `DMA RD` 完成唤醒到 E68 → 完成本轮并回空闲 → 等待下一次 `FW`。D94/E68 不是两条不同的业务分支，而是同一轮 DMA 读路径的两个睡眠/恢复点，且 **E68 的唤醒源唯一为 DMA RD**（本 trace 8/8 次），**D94 的唤醒源为 FW**（8/8 次）。

### 0.2 固件静态解码结论

- t13 入口 `0xD94`（`runner_fw_1.c:904`）；`0xE68` 位于顺序执行的主干 `0xE50 → 0xE58 → 0xE5C → 0xE60 → 0xE64 → 0xE68` 上，**全 t13 区域没有任何分支或 `0x24` WAIT 以 `0xE68` 为目标**（t13 所有 WAIT 目标是 `0x1064`、`0x10D8`、`0xD94`；分支目标不含 `0xE68`）。
- `0xE68` 指令字 = `0x82852020`；前一条有效指令 `0xE54` = `0x8294A020`，后一条 `0xE6C` = `0x36815EC1`（`runner_fw_1.c:952-958`）。`0xE68` 的 `0x82852020` 与 blockB 失败路径 `0x10EC`（`runner_fw_1.c:1118`）字面相同，但后继不同：`0xE68 → 0xE6C(36815EC1)`，`0x10EC → 0x10F0(8A843E09) → 0x10F4 WAIT`。
- `0x82` 族为内存/IO 访问或 DMA/数据操作一类的指令（**强推断**）：byte1 高 nibble 很可能是基址寄存器（R8..R15），低 nibble 是操作/字段；证据见 §2.2。`0xE68 0x82852020`（`85` → 高 nibble R8）与 t1 CPU_RX 的 `0x139C 0x82E72020`（`E7` → 高 nibble R14）同族，属每次迭代都会执行的正常指令，而不是异常指令。
- **结论 2**：`E68` 是正常每轮迭代都会执行的 DMA RD 唤醒后指令（很可能是对 DMA 读回数据的处理/拷贝），不是显式 WAIT；因此 p134b trace 止于第 3 次 `D94` 是 **缺第 3 次 DMA RD 唤醒/完成**，而不是“t13 执行到一条从未见过的错误分支”。

### 0.3 对“3×D94 + 2×E68”与 q268 PD 消费的修正

- p134b trace（`early_trace=1, early_trace_mode=1, early_trace_task=13, early_trace_wakeup_log=0, early_trace_wrap=1`）只有 5 条有效 CS idle->active：`D94(ts=3397) → E68(ts=3688) → D94(ts=3683) → E68(ts=3976) → D94(ts=119, wrap)`；第 6 条槽位是 `0xDEADDAED` 静态占位帧，其余全 `0xffffffff`。
- 对照 stock 模板，这 5 条 = **2 次完整 `FW→D94 + DMA RD→E68` 业务循环** + **第 3 次 `FW→D94` 唤醒**；之后到 267s dump 再无第 6 条（正常应为 `DMA RD→E68`）。
- 因此 p134b 不是“t13 消费 5 个 PD 后卡住”；更准确的表述是：**t13 完成了 2 轮 D94→E68 业务循环，在第 3 轮 D94 被唤醒后停住，未再获得下一次 DMA RD 唤醒**。
- 与 q268 计数：p134b dump 时 q268 `total_valid=239 / dqm_valid=237`（差 2），且 `copy_pd[2]/[3]` 仍 VALID=1（serial37/36，plen=60，target_mem_1=1、target_mem_0=1 → PSRAM 缓冲）、PDFIFO=0x901（WR1/RD9，差 8 words = 2/2 entries 满）、group8 UPDATE_FIFO=0xa05（WR5/RD5，5/5 空）。差 2 与 2 轮完整循环数值吻合，但要注意：DQM valid 差 2 表示有 2 个 PD 离开 DQM 进入 copy/PDFIFO 路径，**不等于** t13 已将它们全部完成交付；PDFIFO 中仍有 2 个 VALID 也说明“离开 DQM”和“t13 消费完”不是同一个计数。不要用全局 DQM `popped=7`（混有 q256 等队列）直接当 q268 完成数。

---

## 1. 证据文件与哈希

| 文件 | 关键行 | sha256 |
|---|---|---|
| `port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c` | fw_binary_1 自 :34；t13 :904-1138；E54/E68/E6C :952-958 | `222720bc494c8ea2d049a22dc2491cd10c770762377f80ebb1bf54683dc686d4` |
| `port/xrdp/gen-src/rdd/rdd_runner_1_labels.h` | t13 标签 :32，t14 :34 | `2cad491e717521ccb05a2a71c382db8d00ea351653acff653e68a2ed2187406d` |
| `port/rdpa-core/rdp_subsystem/rdp_drv_shell.c` | scheduler 事件名 :114-153；CS 解码 :156-201；trace dump :198-260 | `68ecea648dbcff94a6f86d1b31a8c11f09068cccba9213494dc0f86f5c0921dc` |
| `port/xrdp/gen-src/rdd/rdd_data_structures_auto.h` | TRACE 结构/字段 :1103-1247；UPDATE_FIFO :1451-1482；scratchpad :2501-2514 | `330bf6c16757b4dd7acbbca2bf877cdeefa2d37122c20f97a986d16f50c213ba` |
| `port/rdpa-core/rdp_subsystem/XRDP_QM_AG.c` | target_mem 文档 :3284/:3303 | `09f424bb87368531dba44e3409a744ff3ce7c242a88ca575454d93aaf9b00eee` |
| `port/rdpa-core/rdp_subsystem/data_path_init.c` | RNR DMA 配置 :1200-1224 | `8d8f4c22e0afa116d3824fa4394b494d1b52f95c3f6c02789bf49405225cb147` |
| `port/rdpa-core/rdd/rdd_init.c` | t13/t14 context :569-579 | `9ec483f4e45230be4f0a3c8867c43b428d3fbc354583b04a37b430a907effa08` |
| `port/xrdp/xrdp_m3_probe_main.c` | early_trace 参数 :326-340；trace dump :6336-6418；early start :6531-6625；dump :6631-6715；hook :6746-6762；调用 :7491 | `d5573d1d83b6d7cffaea29e9f9c3e0d25900806d634a3be5f17fe886e7a6228b` |
| `port/owrt-test/logs/p135stock-trace-dmesg.txt` | 8 周期 trace :4-36 | `ba9ad967e70261ba6f08c0fcb843e5640eec99644acc6211f372a9402d5f330d` |
| `port/owrt-test/logs/p135stock-rnr-setup.txt` | 配置 :1583/:1602/:1622-1629/:1706-1709 | `5b9090d24de938136aecc8927826e43a0d54cd99c3c29aae5e275ab1b32f69a4` |
| `port/owrt-test/logs/p135stock-host-capture-console.txt` | host burst 摘要 :9-14 | `e7f4a7889f2b02448c0a4a7b7ec53af013028ab28a2cdd48850e94727bb14729` |
| `port/owrt-test/logs/p135-probe2-clean.txt` | stock cfg_pc_sts=0x1048 / sts pc=0xef8（:528-532、:610-621、:177-190、:1270附近） | `891b3bfc22c394b37f54b9eaf37693a47d75589be03cbc0a83ef5bbef2fc3558` |
| `port/owrt-test/logs/p134b-earlytrace-dmesg.txt` | M3 trace：5 条 CS + 0xDEADDAED | `f434ea81ab0e6880514fa2d266dc5dbb4b54469d63b534363dcefc9f74605818` |
| `port/owrt-test/logs/p134b-dmesg.txt` | M3 baseline：q268、VIQ28、credit、PSRAM 等 | `a821eaaf5af2851458c73f6b8e7003143acf2e38b7eff58be613fbd26886707d` |
| `port/owrt-test/logs/p134-summary.txt` | p134 全量摘要 | `f2e146b30d50d14b37c846568fd1b814f5bf53e0a0dab333b8c6cf2b235bb007` |
| `port/owrt-test/logs/p134b-run-console.txt` | p134b 运行时间线 | `599610f5f26f0b34784fff90bb19012122436e84b05e7a2d76db25533056d14a` |
| `port/owrt-test/logs/p134b-earlytrace-console.txt` | p134b 早期 trace 控制台 | `ca9ada043fc696f2fe67f12b6428c4a8d33de2f8899e357d903746e2f298eba1` |

---

## 2. t13 静态布局与指令族解码

### 2.1 t13 关键地址与代码块（word 地址 = 行号对应的 `fw_binary_1[]` 下标×4）

- 入口 `0xD94`（`runner_fw_1.c:904`）：
  - `0xD94 80d5a000; 0xD98 a8d60404; 0xD9C b08001b4; ... 0xDB8 b0900014; 0xDBC 06400377→0xDDC`（条件分支跳过 `0xDC0..0xDD8`）
  - `0xDDC..0xDF0`：`ad5c24e0 a95cb810 a9598fad a950840c ad498a00 cc042280`（与 t1 `0x11A0..` 同构，形似 PD 描述符解析/初始化）
  - `0xDF4..0xE14`：`32f15e02 33115e61 32a15ec1 ac87ae00 96d400c0 ac879760 120544c3 0264e38f 84f8a140`
  - `0xE18 06210388→0xE20; 0xE1C 80f7a1a0; 0xE20 0a8c6004; 0xE24 b0910004; 0xE28 8407a120; 0xE2C 06010446→0x1118; 0xE30 b0904004; 0xE34 8407a120; 0xE38 06010446→0x1118; 0xE3C b1116784`
  - `0xE40 9c852100; 0xE44 32f15e82; 0xE48 32915ef0; 0xE4C 808421e0; 0xE50 06220396→0xE58; 0xE54 8294a020; 0xE58 fc000000; 0xE5C d3142107; 0xE60 fc000000; 0xE64 fc000000; 0xE68 82852020; 0xE6C 36815ec1; 0xE70 1626a0b2; 0xE74 30888003`
  - `0xE78..0xE9C`：`a8900408 aca9ae40 0a99f878 ad69c800 adacb800 80d02140 8ad6a3e0 8316a400 81442220 066203aa→0xEA8`
  - `0xEA0 8154a000; 0xEA4 8154a020; 0xEA8 32f16680; ... 0xEB0 b1700004; ...`
  - 主体循环 `0xEE4..0xFD0`、`0xFE0..0x1058`（含多处条件分支/辅助路径；详见 task-94 报告与原始 dump）
  - `0x105C 0600042c→0x10B0`（到 blockA/失败路径）

**blockA（0x1060..0x1088）**：
```
0x1060 b1100004   ; B1 族立即数/寄存器操作（R1=0 或 addi）
0x1064 32a5c026   ; 轮询起点 A
0x1068 32d5c045
0x106C b0f07124   ; R15=0x712（1810）
0x1070 12053404
0x1074 06800423   ; 条件分支 -> 0x108C（成功）
0x1078 82a6a020   ; 失败路径：0x82 族操作
0x107C 8aa53e09
0x1080 24010647   ; WAIT -> 0x1064
0x1084 cc07800d
0x1088 fc000000   ; NOP
```

**blockB（0x10BC..0x110C）**：
```
0x10BC..0x10D4：a9240fa0 a924a003 a9347400 a9389800 b0801004 a930841d a9842407
0x10D8 3285c026   ; 轮询起点 B
0x10DC 32a5c045
0x10E0 b0907124   ; R9=0x712（1810）
0x10E4 12042804
0x10E8 06800440   ; 条件分支 -> 0x1100（成功/回入口）
0x10EC 82852020   ; 失败路径：与 E68 同字
0x10F0 8a843e09
0x10F4 24010d87   ; WAIT -> 0x10D8
0x10F8 cc04800d
0x10FC fc000000   ; NOP
0x1100 06800365   ; 条件分支 -> 0xD94
0x1104 3685c045
0x1108 cd24c30a
0x110C 2400d947   ; WAIT -> 0xD94
```

**备用路径 0x1118..0x112C**：`b0800064 50140409 07800347(调用 0xD1C) b0f002e4 fc000000 06800365→0xD94`。
**共享 helper 0xD1C..0xD58**：`0a09f806 ad59c000 b1400004 20800000 b0f00174 cc0782a3 ad59b800 b143fff4 840aa280 06008356→0xD58 a957980e b1400004 20800000 b0f00304 cc07a286 20000000`；`B143FFF4` 按 §2.2 解码是 **R4=0x3FFF**（不是 0xFFF），更像 14-bit 掩码/计数处理；`0x10B0`/`0x1120` 的 `07800347` 很可能是 `call 0xD1C`（**推断**，0xD1C 末尾 `0x20000000` 形似 RET）。

### 2.2 B0/B1 与 0x82 族字段（高置信推断）

- **B0/B1**：bits23..20 = 目标寄存器号（R0..R15，byte1 高 nibble）；bits19..4 = 16-bit 立即数；低 nibble = 4 或 8（bit2 区分 B0/B1/子操作，语义未证）。例：
  - `0xE3C B1116784` → R1=0x1678（`CPU_RX_COPY_LOCAL_SCRATCH`）
  - `0xE30 B0904004` → R9=0x400（`CPU_RX_SCRATCHPAD`）
  - `0xE24 B0910004` → R9=0x1000
  - `0xE54 0x8294A020`：byte1 高 nibble 0x9=R9；此时 R9 刚在 0xE30 被置 `0x400`（若中间未改写，则访问 CPU_RX_SCRATCHPAD，强推断）
  - `0xE68 0x82852020`：byte1 高 nibble 0x8=R8；R8 初始在 0xD9C 被置 `0x1B`，但主体 `0xDDC..0xE4C` 可能改写 R8，**无法从字节码静态确定 E68 的精确访存地址**
  - t1 同类：`0x1178 B0A15F04`→R10=0x15F0（`CPU_RX_LOCAL_SCRATCH`）、`0x117C B1813EC4`→R8=0x13EC（`CPU_RX_INTERRUPT_SCRATCH`）；t1 `0x139C 82E72020` byte1 高 nibble E=R14（t1 R14=0x13D00400）→与 E68 的 `82852020` 同属 `0x82 <baseReg><field> 20 20` 族。
- **0x82/0x8A**：`0x82` 族 byte1 高 nibble 选中基址寄存器（R8..R15），低 nibble 为字段/操作；`0x8A` 经常成对出现（可能是读+写/清/提交）。支持例：
  - t2/t11/t14 update 循环 `82B5A080` / `8AB5A408`：byte1 高 nibble B=R11，而三者上下文 R11 正是各自 UPDATE FIFO 表地址（0x1540/0x1640/0x16C0）
  - `0xE54 8294A020`（R9=0x400 scratchpad）与 t13 blockB 失败 `0x10EC 82852020`（R8，0x10CC 刚设 R8=0x100）
  - t1 `0x139C 82E72020`（R14 指向 0x13D0/0x400 打包）
- **限制**：仓库、vendor、web 均未找到 RNR ISA/汇编器/反汇编器/模拟器/微码 C 源；`0x82` 的具体操作（load/store/CSR/test/第2操作数偏移）与 B0/B1 bit24 语义未证。报告只把它当“内存/IO/DMA 数据操作族”的强推断，不把立即数/寄存器值当作已证明的地址。

### 2.3 t13 上下文与表指针（事实）

- context（`port/rdpa-core/rdd/rdd_init.c:569-579`；p116 pre-enable 实测 `board-p116-load.txt:131-142`）：
  - R11 = `0x13F0_1480`：低 16 位 PD FIFO 表 0x1480（q267/q268 共 4×16B；q268 占 0x14A0/0x14B0），高 16 位 dispatcher credit 表 0x13F0（3×4B）
  - R12 = 0
  - R14 = `0x13D0_0400`：低 16 位 CPU_RX_SCRATCHPAD 0x400（64×8B，512B），高 16 位 CPU_RX_PSRAM_GET_NEXT_SCRATCHPAD 0x13D0（4×4B）
  - R16 = `0x0D94_0000`（入口 PC 标签；不是 MMIO/RAM 变量）
- t14（`0xD5C`）：R11=`0x16C0`（UPDATE FIFO）、R12=`0xD9`（`(13<<4)+9`，软件唤醒 t13 的请求值）、R16=`0x0D5C_0000`。
- 表地址常量（`port/xrdpa-core/rdd/rdd_runner_defs_auto.h` / `port/xrdp/analysis/` 既有报告）：0x400 scratchpad、0x13D0 PSRAM_GET_NEXT、0x13F0 credit、0x1480 PD FIFO、0x16C0 UPDATE FIFO、0x1678 CPU_RX_COPY_LOCAL_SCRATCH（8B）、0x15F0 CPU_RX_LOCAL_SCRATCH（16B）、0x3000 ring descriptor table（t1/t3 用，t13 上下文无此指针）。
- t13 上下文只有上述 4 个表/指针；**没有 ring/feed descriptor 指针、没有 host buffer 地址、没有 0x1570/0xB00/0x13C8 中断合并/ITR 指针**。因此 t13 的停顿只能在与这 4 个表相关或 RNR 内部/DMA 硬件资源上，不可能是直接轮询 host ring。

---

## 3. Stock 实机 trace 的判读意义（为何这是决定性证据）

1. **E68 的唤醒源被直接观测为 `DMA RD`，D94 的唤醒源为 `FW`**：`p135stock-trace-dmesg.txt:5-36` 8/8 次一致。vendor 事件表（`port/rdpa-core/rdp_subsystem/rdp_drv_shell.c:119-121`）中 bit10=`DMA RD`、bit1=`FW`、bit2=`FW wakeup`、bit0=`Timer`、bit8=`RAM RD`、bit9=`DMA WR reply`、bit11=`DMA WR`。
2. **D94→E68 是每轮正常路径**：8 个周期全部在 D94 后约 330 ticks 进入 E68，间隔与 M3 的 291/293 ticks 同量级；说明这两点不是异常分支，而是“收到 FW/更新通知→处理→DMA 读完成→继续”的固定节奏。
3. **D94 前是 `FW` 而不是 host CPU/BBRX 中断**：与“t14 通过 C2 指令软件唤醒 t13（R12=0xD9）”或 QM update FIFO 的固件事件链一致（注意：C2 指令究竟产生事件 bit1 `FW` 还是 bit2 `FW wakeup`，因无 ISA 文档尚未最终证明；这里只确认唤醒源名为 `FW`）。
4. **E68 是 DMA RD 完成后的首个执行点**：由于 trace 的 CS idle->active PC 是任务被调度恢复的位置（task-96 已由 p100-F 的 t3 ev1/ev2=0x1888 证明），E68 就是 t13 等待 DMA RD 完成后恢复执行的 PC。结合 E68 无任何分支/WAIT 指向，且不在显式 `0x24` WAIT 指令上，最可能机制是：**`0x82852020` 所在访存/DMA 数据操作隐式阻塞（或为等待 DMA 读结果的指令），RNR 在 DMA RD 完成时把任务恢复到 E68 重试/继续**。这比“E68 是普通算术/控制指令”更符合 stock trace。
5. **E68 与 t1 0x139C 0x82E72020 同族**：0x82 族是常规数据/内存操作；t1 的该指令在 CPU_RX 循环中执行；因此 E68 不是错误处理/异常处理专用指令，而是每次正常处理都会走到的数据路径指令。

### 3.1 为什么 p134b 只看到 5 条而不是 6 条完整事件

p134b 使用与 stock trace 几乎相同的 `trace_config`（mode=1 task13, wrap=1），**唯一关键差异是 `early_trace_wakeup_log=0` → `trace_disable_wakeup_log=1`**（`xrdp_m3_probe_main.c:6580`），因此 **scheduler ev3 被抑制**，只记录 CS ev1（idle->active）：

- 正常完整序列（stock，开启 wakeup log）：`ev3 FW → ev1 D94 → ev3 DMA RD → ev1 E68 → ev3 FW → ev1 D94 → ...`
- p134b 实际序列（关闭 wakeup log）：`ev1 D94 → ev1 E68 → ev1 D94 → ev1 E68 → ev1 D94`，共 5 条，之后无第 6 条。
- 若第 3 轮正常，应出现第 6 条 `ev1 E68`；缺失说明第 3 轮 `DMA RD` 唤醒/完成没有发生（或 t13 在第 3 次 D94 后进入了不会产生 CS 恢复事件的等待/阻塞）。

---

## 4. 第 3 次 D94 后 t13 可能等待的对象（按优先级）

t13 静态上只有三处显式 WAIT（`0x1064`、`0x10D8`、`0xD94`）与无显式 WAIT 的隐式阻塞点（E68/DMA）；结合上下文只有四张表与 RNR DMA 配置，按最可能到次可能排序：

### P0：RNR DMA RD 完成（E68 路径）——最高可能

- **依据**：stock 的 E68 8/8 次都由 `DMA RD` 唤醒；M3 已有 2 次完整 `D94→E68` 后停在第三次 D94；q268 两个 pending PD 均为 PSRAM target（`target_mem_1=1`、`target_mem_0=1`，`port/rdpa-core/rdp_subsystem/XRDP_QM_AG.c:3284/3303` 文档：target_mem=1 = located in PSRAM；target_mem=0 = DDR）；q268 `copy_dec_profile=HIGH, ddr_copy_disable=1`（`data_path_init.c:2085-2096`），因此 QM 不直接 DDR copy，必须由 t13 走 RNR DMA/PSRAM 读路径。
- **可能子原因**：
  1. 第 3 个/后续 PD 的 PSRAM buffer 地址（bn0/serial 对应）无效、越界、未归还或未被 SBPM/PSRAM pool 正确映射，导致 RNR DMA read 无响应/错误响应；
  2. RNR DMA 引擎请求已发出但 PSRAM/BBH 完成响应未返回（PSRAM 控制/时钟/总线、BBH coherency、DMA 队列 back-pressure）；
  3. DMA 请求尚未发出：t13 在 E68 前的某条 `0x82`/同步指令/条件路径上因缓冲或 credit/coherency 条件不满足而阻塞。
- **反证/约束**：前两轮 DMA RD 已完成，说明 RNR DMA 静态配置与 PSRAM 路径至少对前两个 buffer 可用；因此“PSRAM 时钟完全没开/RNR DMA 配置完全错”不是最可能（`p116-summary` 已观测 AG VA 写 PSRAM clock gate `0xffff80008468000c` 0→0xc801 回读成功；p111/p112 的 RNR +0x40 `00400380 00000826` 也 stock/M3 相同，DDR buf_size=4=2048、PSRAM buf_size=0=128，`rdp_common.h:75`）。更像“第 3 个 buffer/顺序条件”触发的问题，而非完全没配。
- **RNR DMA 配置事实**：`data_path_init.c:1200-1224` 设 DDR base/size（来自 FPM）与 PSRAM base = `xrdp_virt2phys(PSRAM)+MEMORY_DATA` >>20，PSRAM buf_size=`DMA_BUFSIZE_128`；stock `driver rnr_regs grc RNR_1` 输出 dma_base=0x380/buf_size=4（DDR）与 psram dma_base=0x826/buf_size=0（PSRAM=128B），见 `p135-probe2-clean.txt:273-277`。

### P1：blockA（0x1064）/ blockB（0x10D8）/ 主 WAIT（0x110C）条件不满足

- blockA/B 是两个结构平行的轮询闸门：起点 `0x1064`/`0x10D8`，分别用 `32A5C026/32D5C045` 与 `3285C026/32A5C045` 检查条件；失败路径 `82A6A020/8AA53E09` 或 `82852020/8A843E09` 后进入 WAIT（0x1080→0x1064 / 0x10F4→0x10D8）；就绪则跳到 0x108C / 0x1100。两边立即数都是 `0x712`（1810，像 spin/超时计数）。
- 若第 3 次 D94 后某个条件失败（例如 dispatcher 可用 credit/coherency、PSRAM 缓冲阈值、BBH 返回状态），t13 会睡在 0x1064/0x10D8/0xD94，且不会产生 CS idle->active，直到相应事件到来；这与“第 5 条 D94 后无事件”也一致。
- **与 P0 的区别**：P0 是隐式 DMA 等待/阻塞（没有执行到 WAIT 或卡在 E68），P1 是显式 `0x24 WAIT` 睡眠；靠 p136 E1 的 scheduler event 缺失类型 + E2 的 active->idle (ev2) 可区分。
- **为什么不是 credit 表本身首卡**：t13 已成功完成 2 轮，说明已有 credit 足够跑通；当前 VIQ28 credit=20（guaranteed=16、common_max=689），0x13f4=credit，0x13f8=(credit-16) mod 4096；p87/p133 手工改 0x13f4/0x13f8 或清 0 都不能恢复；credit 冻结是“没有完成 PD 返还 credit”的下游结果，不是首个阻塞点。

### P2：其他已排除/低概率项

- host feed/recycle/ring17/18 缺失：p116/p119/p134b 已 `recycle_rings=1 ring34=1`，feed ring 正常、ring17/18 created=1，q268 仍冻；t13 上下文也没有 ring 指针，故非首卡。
- PSRAM clock gate 写偏：p116 AG VA 写 `0x82600000+0x8000c` 型映射的回读成功，且若完全未开前两轮不会成功；仍保留“PSRAM 数据窗口别名/DMA 地址映射异常”作为待测次级因素（见未决项）。
- QM/DQM/group8 静态配置：stock 与 M3 相同；t14 update FIFO 5/5 空，t14 正常工作；VIQ28 target=0xd27e、guaranteed=16 相同。
- 中断合并 0x1570/0xB00：属 t3 的 ring coalescing 路径，t13 上下文无此指针，且非 t13 首卡必需。

---

## 5. 与 probe 现有证据的对照（p134b / p135）

| 观测 | 值 | 解读 |
|---|---|---|
| p134b M3 trace | `D94,E68,D94,E68,D94` 共 5 条 CS，后 127 槽 FF；第 5 槽 `0xDEADDAED` 占位（acc=0xAED 无事件） | 2 轮完整 + 第 3 次 FW 唤醒后无后续；因 wakeup_log=0 看不到事件类型 |
| stock trace | 8×(FW→D94, DMA RD→E68)，32ns ticks，D94→E68 ~330 ticks | 正常每轮需要一次 DMA RD 唤醒；E68 是 DMA 读路径 |
| q268 PDFIFO | `0x901`（WR=1,RD=9，差 8 words=2/2 entries 满） | q268 PD FIFO 满；两个 pending PD |
| q268 update FIFO | `0xa05`（WR=5,RD=5，空） | t14 已消费 5 条 update；t14/组8 update 链正常 |
| q268 DQM | `total_valid=239, dqm_valid=237`，差 2；全局 DQM popped=7（混队列） | q268 有 2 个 PD 已离开 DQM 进入 copy/PDFIFO 路径；差 2 与 2 轮完整循环数值吻合，但不能单独证明 t13 完成数 |
| copy_pd[2]/[3] | `00861085 3c404009 16000844 16004840` / `00861085 3c400009 15000844 15004840`；VALID=1、color=1、flq=268、slq=272、pn=60、bn_num=1、serial=37/36、tm1=1、tm0=1、abs=0、poff=0x12、bn0=0x16/0x15 | 2 个 PD 仍在 PDFIFO 中有效；PSRAM 目标；PD 字段本身不像损坏（护住原值） |
| VIQ28 | credit=20、target=0xd27e、guaranteed=16、common_max=689、coherency_en=0（is_bbh=0） | credit 低但>=guaranteed；冻结是下游未完成的结果；probe/stock 同静态配置 |
| 0x13f0/0x13f4/0x13f8/0x13fc | 0 / raw 0x14000000(swab=20) / raw 0x400(low16 swab=4=(20-16)) / 0 | credit 表 3 字段与 TASK_IDX，与 stock 语义一致；无新 credit 写入 |
| 0x13d0 | 全 0 | PSRAM_GET_NEXT scratchpad 空闲（stock 空闲也 0） |
| 0x400 | 全 0 | CPU_RX_SCRATCHPAD 空闲（stock 空闲也 0；t13 E54 可能访问此表） |
| 0x1678 / 0x15F0 | `001d5806 00010000` / `001d9d06 44020100 100000c4 00000080`（p134b） | local scratch 动态；非停滞直接证据 |
| RNR DMA cfg +0x40 | stock `00400380 00000826`；M3 同（p111/p112 对比） | DDR base0x380/buf4(2KB)、PSRAM base0x826/buf0(128B)；静态配置一致，非“完全没配” |
| PSRAM clock gate | p116 经 AG VA 写 0xc801、回读 0xc801 | 已排除“CPU 侧没写 gate”；仍需注意物理窗口别名待证 |
| host ARP 抓包 | 131 req / 0 reply；t13 只 2 轮 | host 包已进 q268，但 t13 未持续排空；不是 QM 没收到包 |

**最可能卡点（综合）**：第 3 轮 D94 被 FW 唤醒后，t13 在 **DMA RD 读取/等待**（P0）或其后 `blockA/blockB` 条件（P1）停住；从 stock 对照看 P0 概率最高，因为 stock 每轮 D94→E68 均以 `DMA RD` 为唯一中间事件，而 M3 恰好在第 3 次 D94 后缺少该 `DMA RD` 唤醒/完成。

---

## 6. p136 最小验证方案（零代码优先）与判读表

当前 `port/xrdp/xrdp_m3_probe.ko`（p134b 产物，sha256 `abc5721e18a4f833ce25d3722622f20ef941189507048c5667c573230312c1bf`）已包含 early_trace 参数与 hook，无需重新编译即可做 E1/E2。

### E1（P0，首选）：wakeup_log=1 单任务 task13

- 配置：`early_trace=1 early_trace_mode=1 early_trace_task=13 early_trace_wakeup_log=1 early_trace_wrap=1`（其余 P1–P4 与 p134b 相同；`P134_TRACE_PARAMS` 环境变量可覆盖 P5，见 `port/owrt-test/p134b_run.py:10/:113-115`）。
- 流程：stage3 下 `early_trace` 在 `rdp_block_enable` 返回后 arm（`data_path_init.c:2537` / `xrdp_m3_probe_main.c:6746-6762`），等 `earlytrace ARMED`，运行与 p134b 相同的 host ARP/ICMP burst，再 `echo 1 > /sys/module/xrdp_m3_probe/parameters/rnr_trace_early_dump`（或复用 p134b_run.py 的 `TRACE_MODE=after`）。
- **解码提示**：probe 当前 `xrdp_m3_rnr_trace_dump`（`xrdp_m3_probe_main.c:6336-6418`）对 ev3 仍套用 CS getter，所以会打印错误的 `task=`/`pc=`；但 **`acc=` 字段对 ev3 是正确的 scheduler 事件 bitmap**（`RDD_TRACE_EVENT_ACC_TYPE_READ` = bits11..0）。E1 判读只看：`ev=`、`ts=`、`acc=`，忽略 ev3 的 `task/pc`；`acc=0xaed`（或 `w=0xdeaddead`）是静态占位，忽略。bit 名：0 Timer、1 FW、2 FW wakeup、3 CPU、4 BBRX sync、5 BBRX async、6 BBTX、7 Parser、8 RAM RD、9 DMA WR reply、10 DMA RD、11 DMA WR。

**E1 判读表（M3 probe 期望）**：

| 观测到的事件序列（按 ts 顺序，忽略占位帧） | 结论 | 下一步 |
|---|---|---|
| `ev3 FW → ev1 D94 → ev3 DMA RD → ev1 E68 → ev3 FW → ev1 D94`，之后无任何事件（无第 3 个 `ev3 DMA RD`/`ev1 E68`） | **P0 成立**：第 3 轮在 D94 后被唤醒、未等到 DMA RD 完成/未发出 DMA RD | 查第 3 轮对应的 PD/buffer（q268 PDFIFO 当前 2 个 VALID，bn0=0x16/0x15）是否有效；查 RNR DMA/PSRAM/BBH 完成路径；考虑在 stock 上用相同命令/流量做对照 |
| `ev3 FW → ev1 D94 → ev3 DMA RD` 出现，但没有随后的 `ev1 E68` | DMA RD 完成事件到了 scheduler，但 t13 未被调度/恢复 | 查 RNR 使能/调度配置、trace overrun、RNR core 状态；确认该 ev3 是否确实属于 task13 |
| 第 3 个 `ev1 D94` 后出现其它事件（Timer/CPU/BBRX/BBTX/Parser/RAM RD/DMA WR reply/DMA WR）而非 DMA RD | 等待的是另一类资源（如 QM/BBH/credit/PSRAM 事件），不是 DMA RD | 按事件类型定位：BBRX/BBTX/RAM RD → 查 BBH/QM/PSRAM；Timer 为主 → 查重试/超时或中断合并；无 DMA RD → 支持 P0 但需排除事件过滤/记录问题 |
| 第 3 个 `ev1 D94` 后没有任何 scheduler 事件，且后续 dump 的 `q268`/`credit`/PDFIFO 同 p134b | 任务在 D94 后进入睡眠/阻塞且无事件唤醒；与 P0 或 P1 均一致（E1 只给事件名，不能直接区分隐式 DMA 阻塞与显式 WAIT） | 跑 E2 看是否有 ev2 active->idle；若没有 ev2 则更偏向隐式阻塞/硬件 stall（E68/DMA），若有 ev2 则 t13 已让出 CPU，检查为什么没有唤醒事件 |
| trace 中出现 `ev1 E68` 之后仍有多个 `ev3 DMA RD`/`ev1 D94` 周期 | t13 实际在继续运行，问题在别处（如某队列/credit/主机侧） | 重新统计 q268/t14/credit 与最终 PD 状态 |

说明：M3 之前 p134b 用 `wakeup_log=0`，所以没有 ev3；E1 是第一次能把“缺的是 DMA RD 还是其它事件”直接看见的实验。stock trace 8/8 次说明正常每轮在 E68 前必有 `ev3 DMA RD`。

### E2（P1，次选）：all-task mode=0 / wrap=0，看 active->idle (ev2)

- 配置：`early_trace=1 early_trace_mode=0 early_trace_wakeup_log=0 early_trace_wrap=0`（task13 参数在 all-task 模式无效）。
- 预期与限制：
  - mode=0 记录所有任务的 ev1（idle->active）与 ev2（active->idle），不记录 scheduler ev3；128 槽（`RDD_RUNNER_PROFILING_TRACE_BUFFER_SIZE=128`）在 t3/t4 高负载下可能很快被占满；wrap=0 满了就停。应在 ARMED 后立刻做短 ARP burst 并尽快 dump，或后续只改 trace 过滤（本任务不改源码/ko/板）。
  - vendor `print_cs_event`（`rdp_drv_shell.c:156-201`）对 ev2 显示 `prev_task` + `INVALID_PC`（0xaaaa），不使用 entry 内字段；probe 当前打印的 ev2 raw 字段（task/pc）可能只是硬件残留字段，不能把 ev2 打印的 pc 当作切出 PC。判读 ev2 只看“哪个 prev_task 在 ev1 后出现 active->idle”。
  - 若第 3 次 `ev1 D94` 后紧跟 task13 的 `ev2`：说明 t13 在 D94 后某个点 **主动让出/睡眠**（显式 WAIT 或阻塞指令导致 idle）→ 支持 P0/P1 的“睡眠等待”，而不是忙等死循环；由于 ev2 的 PC 不可靠，仍需 E1 事件类型判断。
  - 若第 3 次 `ev1 D94` 后 **没有 task13 的 ev2**：说明 t13 仍处于 active（没有让出），更像在忙循环/硬件-stall（例如 E68 访存/DMA 隐式 stall 未完成，或条件轮询未走 WAIT）→ 强烈指向 P0 的隐式 DMA/访存阻塞，或 blockA/B 条件路径在循环。
  - 若 buffer 被 t3/t4 占满、只看不到 t13：本实验无结论，回到 E1；必要时再考虑小 patch 让 early trace 只记录 task13 的 ev1/ev2 或改成事件触发。

### E3（低优先/可选）：RNR 只读 stall 计数器

- `port/owrt-test/logs/p119-insmod-slice.txt:678-681,944-947` 和 `p133-insmod-console.txt:397-403,633-636` 已显示 RNR1/RNR2 的 `cfg_stall_cnt1/cfg_stall_cnt2/cfg_idle_cnt1/cfg_jmp_cnt` 全 0（`xrdp_m3_probe_main.c:4988-5040` 已读），即便 t13 已卡死；可能未使能或无计数点。stock 侧可只读 `driver rnr_regs get cfg_stall_cnt1 RNR_1` 等做对照，但优先级低于 E1。

### E4（可选）：task14 trace 对照

- `early_trace=1 early_trace_mode=1 early_trace_task=14 early_trace_wakeup_log=1 early_trace_wrap=1`，确认 t14 在 stock/M3 中由什么事件唤醒（预期与 QM update FIFO 相关），以排除 t14 假性健康；已知 t14 5/5 更新已排空，非首卡。

---

## 7. 事实 / 推断 / 未决

### 事实（直接源码/日志）

- stock `p135stock-trace-dmesg.txt:5-36`：8 轮 `Sheduler: FW → D94`、`Sheduler: DMA RD → E68`，调度延迟 14 ticks，D94→E68 约 330–334 ticks。
- `p135stock` 的 BDMF 命令语法用枚举名 `RNR_1`（不是数字 1），`driver rnr_regs get cfg_pc_sts RNR_1` / `sts RNR_1` 可读；`p135-probe2-clean.txt` 中 t=1270.756s `current_pc_addr=0x1048`、t=1271.780s `current_pc_addr=0xef8`，均位于 t13 代码段（0xD94..0x113C），说明 stock t13 活跃时可读到非噪声 PC（idle=1 的 pcsample 低13位噪声结论仅适用于空闲采样/直方图，不能绝对化）。
- 固件 t13：`0xD94` 入口；`0xE54=0x8294a020`、`0xE68=0x82852020`、`0xE6C=0x36815ec1`；无分支/WAIT 指向 `0xE68`；`0xE68` 在顺序主干上。
- `0x82` 族与 B0/B1 字段假设见 §2.2（B0/B1 位域有多个实例支持；0x82 base nibble 有 3 个强例）。
- q268/t13 静态上下文与表指针（§2.3）与 stock 相同；VIQ28 配置/credit 语义、RNR DMA 配置 +0x40、PSRAM clock gate、recycle/feed 状态见 §5 表。
- p134b trace 5 条 CS 与 `0xDEADDAED` 占位帧（acc=0xAED 无事件；probe 对 ev3 误用 CS getter 打印 task7/pc0x6bb4，不代表真实事件）。
- probe `early_trace` 参数与 hook 已接入（`xrdp_m3_probe_main.c:326-340,6531-6625,6631-6715,6746-6762,7491`；`data_path_init.c:2537`）。

### 推断（有证据但未最终证）

- `E68 0x82852020` 是 DMA RD 完成后的数据操作/隐式阻塞点，RNR 在 DMA RD 完成后恢复到 E68；E68 不是异常/错误处理路径。
- 第 3 次 D94 之后缺的是第 3 次 `DMA RD` 唤醒/完成；t13 可能停在 E68 的 DMA 读等待，或在 blockA/B 的条件等待，但 P0（DMA RD）概率更高。
- `FW` 唤醒来自固件/更新通知链（t14→t13 或 QM update FIFO 相关）；C2 指令/R12=0xD9 是否对应 `FW` 或 `FW wakeup` 事件位尚未证明。
- 0x13f4/0x13f8 语义与 stock 完全吻合（credit 与 (credit-16) mod 4096），credit 冻结是下游未完成的结果，不是首卡原因。

### 未决 / 需 p136 或后续验证

- E1 是否在 M3 出现第 3 个 `DMA RD` ev3？若没有，是 DMA 请求未发还是发出未完成？
- 第 3 个 buffer（bn0/serial）与 PSRAM pool/SBPM 状态；stock 上 `0x8268000c` 物理别名现象仍未解释（`p112-stock-psramregs.txt` 读到 PSRAM 数据而非 0xc801）；是否影响 RNR DMA 的 PSRAM 访问需要单独验证。
- `0x82` 指令精确语义（load/store/CSR 等）与 B0/B1 bit24 语义；无 RNR ISA/反编译器，需硬件/固件文档才能彻底消除。
- p135stock trace 只有 8 个周期（32 条 trace），是否因 `dt` 读取长度/缓冲区指针截断，需看 stock trace config 的 trace_buff_len 设定；不影响“每周期 FW→D94、DMA RD→E68”结论。

---

## 8. 可选的最小 probe patch（仅当 E1/E2 仍不足）

1. **修正 `xrdp_m3_rnr_trace_dump` 的 ev3 解码**（`xrdp_m3_probe_main.c:6395-6408`）：按 vendor `print_scheduler_event` 打印 `acc` 位名（bit0..11 表见 §6），不再对 ev3 用 CS 的 `task/pc` getter；忽略 `acc==0xaed` 或 `w==0xdeaddead` 占位；对 ev2 可按 vendor 逻辑显示 `prev_task`/`INVALID_PC`，或至少标注 raw 字段不可靠；累加 timestamp 12-bit 回绕。**E1 当前不 patch 也能用 `acc=` 位掩码判读**，因此此 patch 是可选（改善可读性/避免误读）。
2. **Trace FIFO 有效性元数据**：dump 时打印 `trace_wp`/overrun/`profiling_sts` 等（当前已有 `rnrtrace dump status`），并确认是否截断。
3. **不要**用 `misc mr/mw` 访问物理地址（会把物理地址当 kernel VA，触发 synchronous external abort/Oops，如 22:25 `misc mr 0x82238680`）；RNR_CNTXT post-enable 读为固定 pattern（见 `rnr-context.md`），不要据此判断 context。

---

## 9. 关键代码位置索引

- `port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c:34`（fw_binary_1 定义），`:904`（0xD94），`:952`（0xE54），`:957`（0xE68），`:958`（0xE6C），`:1083-1126`（blockA/B/主 WAIT），`:1118`（0x10EC）。
- `port/xrdpa-core/rdp_subsystem/rdp_drv_shell.c:114-153`（scheduler event 名与 0xAED 规则），`:156-201`（CS ev0/1/2 解码）。
- `port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:1103-1247`（RDD_TRACE_EVENT_DTS 位域），`:1451-1482`（UPDATE_FIFO），`:2501-2514`（scratchpad），`:3230-3243`（PSRAM_GET_NEXT），`:3276-3289`（credit），`:3483-3496`（PD FIFO），`:3707-3718`（CPU_RX_COPY_LOCAL_SCRATCH）。
- `port/rdpa-core/rdp_subsystem/data_path_init.c:1200-1224`（RNR DMA 配置），`:2085-2096`（q268 copy profile/ddr_copy_disable），`:2239-2264`（group8）。
- `port/rdpa-core/rdp_subsystem/XRDP_QM_AG.c:3284`（target_mem=1 PSRAM）、`:3303`（target_mem=0 DDR）。
- `port/xrdp/xrdp_m3_probe_main.c:326-340`（early_trace 参数），`:6336-6418`（trace dump），`:6531-6625`（early start），`:6631-6715`（early dump），`:6746-6762`（post-enable hook），`:7491`（hook 调用）。
- `port/owrt-test/logs/p135stock-trace-dmesg.txt:4-36`（stock 8 周期 trace，决定性证据）；`p135stock-rnr-setup.txt:1583,1602,1622-1629,1706-1709`（trace 配置）；`p135stock-host-capture-console.txt:9-14`（host burst）；`p134b-earlytrace-dmesg.txt`（M3 5 条 trace）；`p134b-dmesg.txt`（M3 baseline）。

---

## 10. p136（wakeup_log=1）与 stock trace2 复核（2026-12-26 11:00 追加）

### 10.1 新证据文件与哈希

| 文件 | 说明 | sha256 |
|---|---|---|
| `port/owrt-test/logs/p136-summary.txt` | p136 完整摘要（时间线、配置、12 条 trace、终态） | `33b0c7110b6759f0cbd75ab316792ab6bf4cf5d99cc58dc90e963d04f617d917` |
| `port/owrt-test/logs/p136-trace-raw.txt` | p136 12 条非 FF trace 原文 | `dfc05073e570edd84dc48da5b59ce55f8c6ee2b5ec0c34fab929dafe54caa9a4` |
| `port/owrt-test/logs/p136-dmesg.txt` | p136 dmesg | `00f258011ea957e6dd941a842ca59b221697ce0772aa3ffbed0e2fc3cb5d4d6c` |
| `port/owrt-test/logs/p135stock-trace2_log.csv` | stock 128 行满 buffer trace（32 周期） | `cd090bfce3a5a5e4a0b4947d96c672fbd13d511a27d7a66106620997e94b080f` |
| `port/owrt-test/logs/p135stock-trace2-dmesg.txt` | stock trace2 原始 dmesg | `f89091032d26d69acdff4391e3a13456854cd8d5125734db51132d9e7cd5ce1e` |
| `port/owrt-test/logs/p135stock-summary.txt` | p135stock 摘要（含 trace2） | `ffbd2c2c8c6ec9ee76b9f67f55cc3f98ccf0f9c8bc51d2da735da5d252e3343b` |

- p136 镜像/模块：`k618p134.elf` sha `818dd74c…`（43,425,800B）、dtb `621fdcc9…`（7,665B）、`xrdp_m3_probe.ko` sha `abc5721e18a4f833ce25d3722622f20ef941189507048c5667c573230312c1bf`（6,353,368B）、`xrdp_m3_probe_main.c` sha `d5573d1d…`；参数与 p134b 相同，唯一差异 `early_trace_wakeup_log=1`。
- p136 板时间线：loaded t=171.519；earlytrace ARM t=172.993-173.053（trace_cfg wrap=1 mode=1 dis_wakeup_log=0 task=13）；stage3 data+token t=173.442；LPORT t=175.024；RX#1/#2 为 ring3 IPv6 mcast（t=179.019/179.170，etype=0x86dd，reason=16）；dump t=190.38-190.60。
- 终态（摘要 §Final）：q268 PDFIFO `0x901`（wr=1, rd=9，2/2 full）、q256=`0x808`、group8 upd8=`0xa05`（5/5 空）、copy_pd[2]/[3] VALID=1（serial37/36、plen60、bn0=0x16/0x15）；q268 total=169/17990、dqm_valid=167/17870（差 2 在 PDFIFO）、drop=0；DQM 全局 tokens=291/pushed=174/popped=7/queued=167；VIQ28 credit=20；IRQ36=0、rx3=2、rx4=0、feed16/rec17/rec18=0；host ARP 33 请求 / 0 回复。

### 10.2 ev3 task=0 / pc=0x8 / pc=0x1000 是解码伪像，不是真实 task/PC

p136 开启 wakeup_log 后多出的 7 条 ev=3 记录，其 `task=0`、`pc=0x8`、`pc=0x1000` 均来自 probe 复用 CS 字段 getter（`INCOMING_TASK_NUM`、`TASK_PC`）的副作用；ev=3（scheduler event）条目内**没有 task/PC 字段**，只有 `acc_type` 12-bit 事件位图（`RDD_TRACE_EVENT_DTS`：bits11..0；`port/rdpa-core/rdp_subsystem/rdp_drv_shell.c:114-153`）。按原始字 `swab32(w)` 解码：

| 槽 | raw w | swab 后字段 | 真实含义（acc） | probe 误印（CS getter） |
|---|---|---|---|---|
| #0 | `0200bcc6` | ts=3179, ev=3, info=0x2 | `acc=0x2` = bit1 **FW** | task=0, pc=(2<<2)=0x8 |
| #2 | `00040cd9` | ts=3472, ev=3, info=0x400 | `acc=0x400` = bit10 **DMA RD** | task=0, pc=(0x400<<2)=0x1000 |
| #4 | `0200dc80` | ts=2061, ev=3, info=0x2 | FW | task=0, pc=0x8 |
| #6 | `0004ac93` | ts=2362, ev=3, info=0x400 | DMA RD | task=0, pc=0x1000 |
| #8 | `0200dcc1` | ts=3101, ev=3, info=0x2 | FW | task=0, pc=0x8 |
| #10 | `0200dce8` | ts=3725, ev=3, info=0x2 | FW | task=0, pc=0x8 |
| #11 | `02003c05` | ts=83（回绕后 4096+83=4179）, ev=3, info=0x2 | FW | task=0, pc=0x8 |

因此 7 条 ev=3 的真实身份是 **5×FW（acc=0x2）+ 2×DMA RD（acc=0x400）**；pc=0x8/0x1000 只是 `((acc & 0x1fff) << 2)` 的结果（0x2<<2=0x8，0x400<<2=0x1000），与 task13 实际 PC 无关（ev3 的 task13 PC 显示为 0 也因 bits17..14=0）。

### 10.3 p136 事件序列（时间戳 12-bit 解开回绕后）

- 完整序列：
  - `FW(3179) → CS idle->active t13 D94(3193)`（差 14 ticks）
  - `DMA RD(3472) → CS idle->active t13 E68(3486)`（差 14 ticks）
  - `FW(2061+4096=6157) → CS D94(6171)`（#5 ts 2075+4096，差 14）
  - `DMA RD(6458) → CS E68(6472)`（#7 ts 2376+4096，差 14）
  - `FW(7197) → CS D94(7211)`（#8 3101+4096，差 14）
  - `FW(7821)`（#10 ts3725+4096，距第 3 次 D94 610 ticks≈19.5µs）
  - `FW(8275)`（#11 ts83+8192，距 #10 454 ticks≈14.5µs）
- 第 3 次 D94 之后只有 2 条 FW 调度事件，**没有 DMA RD、也没有任何后续 CS idle->active/active->active**；此时 PDFIFO 0x901 已满 2/2、upd8 5/5 空、dump 时 `idle=1, active=0, curr_thread=3`。
- 与 stock 模板完全一致的只有前 5 条（2 个完整 FW→D94 + DMA RD→E68 循环，第 3 次 FW→D94 后停止）；额外 #10/#11 的 FW 是 t14 消费完剩余 update FIFO 条目后继续向 t13 发的软件唤醒请求（5 条 FW 与 5 条 update 条目数值吻合；**强关联，尚非 ISA 级证明**）。它们没有变成新的 t13 执行（无 CS），说明第 3 次 D94 后的 t13 已不在可被 FW 正常调度或已在等待其它事件的状态。

### 10.4 stock trace2（128 行满 buffer）对照

- `p135stock-trace2_log.csv` 满 128 行：scheduler `FW=32`、`DMA RD=32`，CS `idle->active=63`、`active->active=1`；全部 64 条 CS 都是 task13，PC 0x0d94 与 0x0e68 各 32 次；128 行可分成 32 个标准四行组（FW→D94→DMA RD→E68），**无 DMA WR/BBRX/Timer/其它任务/其它 PC**。首 ts=3151、末 ts=73317（已做 16-bit 回绕修正），跨度约 70166 ticks×32ns ≈ 2.245ms（buffer 已满，应为最新 128 条）。
- 唯一异常组在 ts `35599/35734/36065/36079`：`FW→CS active->active D94`（延迟 135 ticks）而非 idle->active（通常 14 ticks），随后 `DMA RD→CS idle->active E68`（14 ticks）。说明正常情况下即使 FW 在 task13 仍 active 时到达，也会在 trace 中产生一次 CS 激活/恢复事件（active->active），不会像 p136 #10/#11 那样只记 FW 而完全没有 CS。

### 10.5 结论更新（对 §4/§6 的修订）

1. **E68 唤醒源确认**：5×FW（D94）与 2×DMA RD（E68）与 stock 8/8 周期完全一致；`0xE68` 是 DMA RD 完成后恢复执行点，`0xD94` 是 FW 唤醒点。
2. **第 3 次 D94 后缺的是第 3 次 DMA RD 完成**：之后仅出现 2 条额外 FW（t14/update 链），既无 DMA RD、也无 CS E68；支持 P0（RNR DMA RD 路径）为最可能卡点。
3. **额外 FW 无 CS**：stock trace2 的 active->active 例证说明正常情况下 FW 仍会引出 CS；p136 中 FW 只被记录而未产生 CS，说明 t13 处于无法被普通 FW 唤醒的状态（等待 DMA RD/显式 WAIT 或阻塞）。配合 dump 时 idle=1/active=0、PDFIFO 满、update FIFO 空，可解释为：第 3 轮在 D94 后未完成 DMA RD 阶段，t13 最终睡在等待上；t14 剩余 2 个 update 的 FW 唤醒没有把它救回。
4. **实验判读**：E1 已完成，结论是“缺 DMA RD、非缺 FW/更新链”；若需进一步区分“DMA 请求已发未回”与“未到发 DMA 就停在 blockA/B/隐式等待”，最小下一步是 E2 all-task mode=0 看第 3 次 D94 后是否有 task13 的 active->idle（ev2）及更早的切出行为；或后续小 patch 在 t13 停住时抓 RNR DMA 状态/在 blockA/B 轮询点增加可见状态。无需再做 wakeup_log=1。
5. `total_cnt=0` 与 `trace_wp=389` 在 p136 中与实际 12 条 trace 不一致（profiling result 计数/指针字段在 earlytrace 下不可靠），判读应以 128 槽 buffer 实际内容为准。
6. 修正 §0.1 中“文件共 8 周期、lead 口述×10”：p135stock trace1 为 8 周期，trace2 为 32 周期满 buffer（128 行）；两者均证明同一 `FW→D94` / `DMA RD→E68` 规律。
