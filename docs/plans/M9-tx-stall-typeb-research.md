# M9 Type B TX 停摆静态调研：core0 / RNR / DS_TM 反汇编与复位路径

- 日期：2026-12-29
- 范围：**纯静态、只读**（未上板、未碰串口/HA、未构建、未改源码）。唯一写入：本文件。
- 输入：`docs/plans/M9-stage3b-rx-results.md:43-55`（§6）、`docs/plans/M9-stage3-board-log.md:195-280`（§15–§23）、`docs/plans/M9-stage2-board-log.md:195-225`、日志 `/tmp/m9w10-t1_full.log`（坏 boot，`/tmp/m9w10-t3_full.log` 同型）、`/tmp/m9w10-t2_full.log`（好 boot）、`port/owrt-test/logs/board-m9j.log`。
- 临时分析产物（/tmp）：`/tmp/fw0.bin`、`/tmp/fw0.dis`（CFE stock image0 反汇编）；`/tmp/fw1.bin`、`/tmp/fw2.bin`。CFE stock image0 md5 = `916928c8f07b6dcd732cea5ab4affd6d`（8192 words，444 个非 NOP word；`port/xrdp/gen-src/rdp_subsystem/runner_fw_0.c` 是另一版 "new" 固件：913 个非 NOP word，DS 布局不同，见 §4.5）。

---

## 0. 结论摘要（TL;DR）

1. **找到了 RNR ISA 工具、固件源码和生成/加载链**：clean-room 的 BCM6856 Runner GEN4 (v41) 汇编/反汇编器 `vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr-asm.py`；板上 core0 运行的正是 CFE `firmware_bin/runner_fw_0.c`（`INST[0..7]` 读回与 CFE 数组逐 word 一致）；CFE 加载序列在 `rdp_drv_rnr.c:138-180`。
2. **PC 单位已确认**：`PC_STS[12:0]` = **指令 word 索引**（不是字节地址，字节 PC = word×4）；`CFG_PROFILING_STS` 的 `CURR_THREAD_NUM[17:14]`/`IDLE_NO_ACTIVE_TASK[13]` 才是"谁在跑/是否空闲"。见 `XRDP_AG.h:3734-3781`、`XRDP_RNR_REGS_AG.c:1404-1416`、`M9-stage2-board-log.md:215`（m9j：写 wake thread1 → PC 0x17..0x19、THR=1、IDLE=0）。
3. **"忙循环"不成立为某个轮询循环**：把 0x1b1..0x1fed 解码到 fw0 后，它既跨 `update_fifo_read`（thread 1 的 update-fifo 消费者，word 338–499）又跨 NOP 填充区（word 500–8191），且坏 boot 的 PC 采样是**按驱动读取动作确定性递增**（每个 2 s TICK +351 word，完整扫过 0x0000–0x1fff 后回绕，~50.4 s/圈）；与此同时 `PROFILING_STS` 多数是 `IDLE=1, THR=1`（空闲、无线程激活）。**结论：PC_STS 在空闲/异常态下不是可靠的"当前执行指令"，没有证据表明 core0 在等某个寄存器/表项。** 好 boot 的空闲 PC 也随读取点变化（TICK→0x115、RXPROBE ondemand→0x13c、M9Z5 ondemand→0x274、boot 早期→0x10cd/0x15ec），说明它是"取指/采样指针"，不是循环位置。
4. **RNR 没有独立 reset 寄存器**：`RNR_REGS` 全表只有 `GLOBAL_CTRL/CPU_WAKEUP/INT/STATUS/PROFILING` 等（见 §3.1），**唯一的核级停/启是 `GLOBAL_CTRL.EN`（+0x00 bit0）**；`EN` 字段文档（`XRDP_RNR_REGS_AG.c:34-49`）：复位后 runner pipe 停止、CPU 可访问 instruction/context memory，"CPU can reset or set this bit"（即清/置 EN），且 fw 也可通过 runner I/O control 的 disable 位清它；`EN=0` 时才能读到真实 INST/CNTXT/MEM。完整重启 = `EN=0`(halt) → 恢复/重装 CNTXT（6858：每线程 0x80B、r16=`thread*0x80+0x28`=`bytePC<<16`）与 DS 表/global regs → `EN=1` → `CFG_CPU_WAKEUP(+0x04)=thread`。crisister 驱动（`bcm6856_natc.c:2723-2745, 2794-2850, 2950-2960`）与 M9 驱动 Stage2（`bcm6858_xrdp_main.c:4355-4420, 4560-4640`）均已实现这套动作，可直接复用。
5. **DSTM 0x1800/0x2a28 不是静态配置**：
   - `0x1808`（entry1）= q161 的 `RDD_SCHEDULING_QUEUE_DESCRIPTOR_DTS`（`rdd_data_structures_auto.h:465-491`）；`0x01010130` 只是 `prefetch_pd=1`（该位**只有 runner fw 会写**，host/CFE 从不写，见 §4.1）；坏 boot 135 s 后它自己变回 `0x01010110` 也证明是动态状态。
   - `0x2a28` = `DS_TM_BBH_TX_QUEUE_ID_TABLE[0]`（`rdd_data_structures_auto.h:1135-1156`、`rdd_runner_reg_dump_addrs.c:180-184`），字段 `bytes_in_bbh:24 + queue:8`，是 **BBH TX0 在途字节计数**（t1 实测 812 → 1604、t3 实测 882；随时间/流量变化），不是可配置项。
6. **最可能的故障侧**（结合静态与现场）：q161 的调度/更新路径卡在 **DS_TM/update-fifo 侧**（thread 1 `UPDATE_FIFO_READ` 负责消费 QM 更新并改 `0x1800` 表；q161 的 `PDFPTR`/`TV` 指针滞留、`UPD_FIFO_PTR` 异常，PDFIFO 只增不减），而不是 core0 在软件轮询。修复重点应放在"能复位/重初始化 core0 线程上下文与 DS_TM 表并重新唤醒"以及"启动/首包顺序与状态自检"。
7. **Top 可试修复**（详见 §5）：① 用 debugfs 做 `EN=0→EN=1` 软停/重启 + 全线程 `wake`（零代码、新证据支持，**注意命令语法**）；② 驱动增加 boot 快照 + wedge 时 halt→恢复 CNTXT/DS_TM→EN=1→wake 的原子恢复命令；③ 启动顺序/首包前自检（等 core0 IDLE 且 `UPD_FIFO`/`PDFPTR` 正常、首包前清 `0x1808` prefetch_pd 与 `0x2a28`）与"门控式 TX 串行化"；长期方案是用 rnr-asm 重编/替换 image0（或改 fw 自恢复逻辑），但风险最高。

> ⚠️ **命令语法勘误**：M9 驱动 debugfs `rw` 解析为 `sscanf("%15s %x %x %x")`，即 `rw <core> <off> <val>`（`bcm6858_xrdp_main.c:3199-3204`）。之前笔记里的 `rw 0 0 0 0x01ffe700`（4 个数字）会被解析成 `core=0, off=0, val=0`，**把 GLOBAL_CTRL 写成 0x0**（清掉 MICRO_SEC_VAL），不是停机。正确写法：`echo "rw 0 0 0x01ffe700" > /sys/kernel/debug/bcm6858_rx_state`（文件在 debugfs 根，`:4815`；`wake <core> <task>` 同理是 `wake 0 1`）。

---

## 1. 任务 1：RNR/runner 指令编码工具、固件源码与生成流程

### 1.1 工具

- **`vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr-asm.py`**（clean-room BCM6856 Runner GEN4 / v41 汇编器+反汇编器+校验器；`--help` 子命令 `asm | disasm | check-trace | test`；ISA word 为大端 32-bit，NOP=0xFC000000）。
  - 反汇编：`python3 .../rnr-asm.py disasm <raw_be_words.bin> [--le-mmio]`
  - 输出每行：`byteAddr [wordIdx] rawWord [PROVEN|UNVERIFIED] mnemonic ...`；少数未建档操作码（op=0x04/0x0a/0x17 等）标 `UNVERIFIED`，不影响主体判读。
- 其它相关工具/引用：`vendor/crysister/.../kmod/bcm6856_natc.c`（含 worker fw 生成数组、halt/load/run、core0 保留 Broadcom fw 的说明）；`vendor/ref/crysister-bcm685xx/` 是同一套参考副本（如有）。
- `CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_runner_reg_dump.c` 有 CFE 自带 runner 寄存器/表 dump 代码（`rdd_runner_reg_dump_addrs.c` 给出 DS 地址↔表名映射，见 §4.2），但**不含 ISA 解码器**；ISA 解码能力只在 `rnr-asm.py` 中找到。

### 1.2 固件源码与板上镜像确认

- **core0 stock image0**：`CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/firmware_bin/runner_fw_0.c`（8192 words；word 0..499 有效代码，word 500..8191 为 NOP 填充）。CFE 加载到核心：`CFE-0034-source/sdkroot/rdp/drivers/rdp_subsystem/xrdp/rdp_drv_rnr.c:138-180`（先把 8192 个 INST word 全写 `RNR_NOP_OPCODE`，再逐 word 覆盖非 NOP；`fw_inst_binaries[]` 来自工程 run_rdp_image 生成数组）。
- core1/2 用 CFE `firmware_bin/runner_fw_1.c`/`runner_fw_2.c`（非 NOP 到 word 705 / 408）。
- 端口另有一套 M8/M9 rdd 生成的 fw：`port/xrdp/gen-src/rdp_subsystem/runner_fw_0.c`（913 非 NOP，DS 布局为 "new"，见 §4.5）。**现场板上 core0 确认跑的是 CFE stock 版**：`M9-stage2-board-log.md` m9i 读回 `INST[0..7] = 06800006 fc000000 fc000000 06800023 fc000000 fc000000 3212a642 3222a683`，与 CFE fw0 word0/3/6/7 完全一致（也解释了 `Stage3 core0 PC=0x10cd` 等落在 NOP 区的早期值）。
- 生成/编译流程：CFE 源码树里未发现自动生成 `runner_fw_*.c` 的 shell/Makefile（固件是 Broadcom 工具链预生成后以 C 数组形式提交）；可用 `rnr-asm.py asm` 从 `.S` 重新生成 C 数组（crisister 的 `rnr_host_bridge.S`/`rnr_worker.S` 就是这么构建的），或直接把 word 数组写回 INST（M9 驱动 Stage2 S2-3 已有 `bcm6858_rnr_probe_fw[]`/`bcm6858_rnr_hb_fw[]` 现成路径）。

### 1.3 复现命令

```sh
# 从 C 数组抽 8192 word（BE）成 bin 后反汇编
python3 - <<'EOF'
import re,struct
s=open('CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/firmware_bin/runner_fw_0.c').read()
body=re.search(r'\{([^{}]*)\}', s, re.S).group(1)
ws=[int(x,0) for x in re.findall(r'0x[0-9a-fA-F]+|\b\d+\b', body)]
open('/tmp/fw0.bin','wb').write(b''.join(struct.pack('>I',w) for w in ws[:8192]))
EOF
python3 vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr-asm.py disasm /tmp/fw0.bin > /tmp/fw0.dis
```

---

## 2. 任务 2：反汇编 fw0 与"忙循环区域"分析

### 2.1 PC_STS 单位与语义（先钉死）

| 证据 | 事实 |
|---|---|
| `port/xrdp/gen-src/rdp_subsystem/XRDP_AG.h:3734-3750` | `CFG_PC_STS.CURRENT_PC_ADDR` = bits[12:0]；`PC_RET` = bits[28:16] |
| `port/xrdp/gen-src/rdp_subsystem/XRDP_AG.h:3754-3781` | `CFG_PROFILING_STS`：`TRACE_WRITE_PNT[12:0]`、`IDLE_NO_ACTIVE_TASK` bit13、`CURR_THREAD_NUM[17:14]`、`PROFILING_ACTIVE` bit18 |
| `docs/plans/M9-stage2-board-log.md:215`（m9j） | 写 `CPU_WAKEUP=1` 后 `PC_STS=0x19`，对应探针固件 word 23 的自旋 `jmp 23` 与 word 24/25 延迟槽；CNTXT.r16 写入的是 `bytePC<<16`（0x18=word6×4） → **PC_STS 为 word 索引，字节 PC = word×4** |
| `docs/plans/M9-stage3b-rx-results.md:52` | 现场记录 0x115/0x13c/0x1b1..0x1fed 也是同一 word 索引单位（0x1fed = word 8189，正好在 8192 word 空间内） |
| `m9w10-t2_full.log:786,895,968,1069,1160` | 好 boot 同一空闲核在不同读取路径给出的 PC：`0x10cd`（boot 2.08s）、`0x15ec`（RXPROBE[pre] 3.44s）、**`0x115`（TICK，6s 之后恒为这个值）**、`0x13c`（RXPROBE[ondemand] 19.6s/78.8s）、`0x274`（M9Z5[ondemand] 21.0s/80.3s） |
| `m9w10-t1_full.log:1053,1499,2989,3085,3168` | 坏 boot：TICK 0x115→0x274→0x1b1→…，之后每个 TICK +351 word 线性扫过 0x0000–0x1fff 后回绕；同时 `M9Z5[ondemand] PROF=0x00006000`（`THR=1, IDLE=1`） |

**推论**：`PC_STS` 在空闲态不是"当前正在循环的指令"。好 boot 也会给出 NOP 区值（0x10cd/0x15ec/0x274）和不同代码区值（0x115/0x13c），且三者**按读取路径固定**、与历史无关；坏 boot 的差异是 TICK 路径不再稳定回 0x115，而是按驱动读操作数确定性前移。用 PC 低 13 位判断"core0 在忙等哪个条件"不可靠，需结合 `PROFILING_STS` 的 IDLE/THR 与 DS_TM 表状态。

### 2.2 fw0 (CFE stock) 控制流/函数图

地址以字节给出（`CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_runner_0_labels.h:6-18`；word = 字节/4）：

| 字节 PC | word | 反汇编位置/性质 | 语义 |
|---|---|---|---|
| 0x0000 | 0 | `jmp 0x0006` | 复位/boot 入口（延迟槽 NOP） |
| 0x000c | 3 | `jmp 0x0023` | trap/debug 向量 |
| 0x0018 | 6 | `initialization_task`（w6..16） | 读 global regs `0x2a64..0x2a78`、`io_cfg 0x2402/0x2602`，末尾 `ctx_sleep 0x0,0`（w16） |
| 0x008c | 35 | `debug_routine`（w35..~138） | 保存 r0..r31 到 `0x1d80..0x1df8`、`rd_sr 0x800082`、`trap_ret`；含 `0x2a80`（TASK_IDX/flush 相关）访问 |
| 0x0178 | 94 | `tx_task_wakeup_request` | thread 4..10（LAN0..6/调度线程）唤醒恢复点；该线程主体在 w94..177，末尾 `ctx_sleep 0x178,7`（w221） |
| 0x02c8 | 178 | `scheduling_update_status` | 调度状态更新；中途 `ctx_sleep` 恢复点之一（w196/202/206/209/213/218/221） |
| 0x0350 | 212 | `scheduling_action_not_valid` | 语义校验/降级路径（含 `basic_scheduler_update_dwrr` w275 调用段） |
| 0x045c | 279 | `flush_task_1st_wakeup_request` | thread 2（flush task）入口；休眠 `ctx_sleep` 在 w332/335 等 |
| **0x0548** | **338** | **`update_fifo_read_1st_wakeup_request`**（thread 1，w338..499） | QM→RNR 更新事件消费者；末尾 `ctx_sleep 0x054c,7`（w390，恢复在 w339） |
| 0x01f4 之后 | ≥500 | **NOP 填充**（`0xfc000000`），一直 8191 | 非代码 |

补充：`fw0` 中 `ctx_sleep mask,resume` 指令共出现在 word 16/196/202/206/209/213/218/221/332/335/390（即各线程的主等待原语）；另有 `ret.yield`、`bb_msg` 与循环（如 w411..451 对 `0x2a80` 的 5-word flush vector 做 ≤5 次迭代）。**fw0 不存在覆盖 0x1b1..0x1fed 的忙等循环**：该字节区间 = word 433..8189，横跨 update_fifo_read（433..499）和整段 NOP 区。

### 2.3 0x115 / 0x13c / 0x1b1..0x1fed 的落点

| PC（word）| 字节 | 位置 | 指令 |
|---|---|---|---|
| 0x115 (277) | 0x454 | `basic_scheduler_update_dwrr` 内（w275 起） | `subs r14,r14,r25` |
| 0x13c (316) | 0x4f0 | 调度/flush 区（w279..337） | `ins r18,r13,9,0,7` |
| 0x17c (380) | 0x5f0 | `update_fifo_read` 内 | `shl r13,r1,r12` |
| **0x1b1 (433)** | 0x6c4 | **`update_fifo_read` 内** | `ld.d.alt r20,[r12+8]` |
| 0x274 (628) | 0x9d0 | **NOP 填充区** | `0xfc000000` NOP |
| 0x337 (823) / 0x0f3b (3899) / 0x1b0d (6925) / 0x1e97 (7831) / 0x1ff6 (8182) | — | 全部 ≥0x1f4=500，NOP 区 | NOP |

坏 boot t1 采样轨迹（同 b58/b75 汇总并对照日志行）：
- 12.48 s 0x274 → 14.65 s 0x1b1（首个 TX 之后）→ 15.389 s STAT[wedge] 0x337 → 16.2 s 0x1b0d → 16.8 s 0x1e97 → 18.97 s 0x1ff6 → 25.86 s 0x998，随后每个 TICK +351 word（0x15f）扫过 code+NOP 并 mod 0x2000 回绕（23.3 TICK/圈 ≈ 50.4 s）；中间 ondemand 读（RXPROBE/Z5）会叠加 +0x186/+0x1b2/+0x38a… 等固定偏移（`m9w10-t1_full.log:1150` 20.06 s RXPROBE ondemand PC=0x17c；:1241 21.43 s Z5 PC=0x350；:1587 35.81 s RXPROBE 0xc21；:1678 37.18 s Z5 0xdf5…）。
- 与此对照，好 boot `m9w10-t2_full.log:1160` Z5 ondemand 始终 `PC=0x274`，而 TICK 始终 `0x115`。

### 2.4 update_fifo_read（thread 1）在等什么

`/tmp/fw0.dis` w338–499 显示该线程是**事件驱动**而非轮询：

- w338：`ld.b r27,[0x2a95]` → `DS_TM_FIRST_QUEUE_MAPPING_ADDRESS`（值 0xa0=160，即 q160 起的 DS_TM 队列映射基，`rdd_runner_defs_auto.h:135`）。
- w339：`ld.b r20,[0x2a26]` → `DS_TM_SCHEDULING_GLOBAL_FLUSH_CFG`（`rdd_runner_reg_dump_addrs.c:164`）。
- w340：`ld.w r8,[r11]` → r11 由 CFE 上下文初始化为 `IMAGE_0_UPDATE_FIFO_TABLE_ADDRESS = 0x2a40`（`rdd_runner_defs_auto.h:117`，`rdd_init.c:213`）；读取 update-fifo 头指针/条目。
- w341/w358/w374：依 r20 与状态位分支；正常路径解出 queue 相对索引（`subs r17,r8,r27`、`ins/shl`）后更新：
  - 复杂调度器/调度队列描述符（`r12/r14` 基址来自线程 1 上下文：r14=`COMPLEX_SCHEDULER_TABLE|SCHEDULING_QUEUE_AGING_VECTOR`，r11=`UPDATE_FIFO_TABLE`，r10=`BB_QMRNR_GRID|BBH_QUEUE_TABLE`，r9=`SCHED_QUEUE_TABLE|BASIC_SCHEDULER_DS`，r12=`PD_FIFO_TABLE<<16`，见 `rdd_init.c:208-213`）；
  - 具体就是 `0x1800` 表项（例如 w360 `st.w.alt r19,[r14+r13]`、w342/w346 的 `ext`/`shl` 掩码更新）；
  - 读 `0x2a80`（`DS_TM_SCHEDULING_FLUSH_VECTOR`，`rdd_runner_reg_dump_addrs.c:234`）逐 word 处理（w411–451，`cmpi r24,0x14; bmi`）；
  - 向 QM 发 `bb_msg`（w386 `cmd=0x03`、w387/499 `cmd=0x01/0x00`）作为回执/触发；
- w390：`ctx_sleep 0x054c, 7` —— **睡眠等待 BB/中断唤醒**（resume=0x54c word 339），没有自旋等待位。

因此若 update_fifo 线程被异常状态卡住，软件形态是"睡在 `ctx_sleep` 或上下文错位"，而不是"在 0x1b1..0x1fed 里反复读某个寄存器"。什么输入会让 core0 进入这种状态：
- 线程 1 被 `CPU_WAKEUP=1` 唤醒但上下文（尤其 r16=entry bytePC、r8..r14 表基址）被破坏 → 飞到 NOP 区/错误代码（NOP=0xfc000000 解码为 `curse`? 需确认；或 `ctx_sleep` 永不返回）；
- update-fifo 条目队列状态（0x2a40 表头 / 更新事件）与 QM 侧不同步（坏 boot 下 q161 PDFPTR 异常、`UPD0` 在 134 s 变成 `0x00000804`）；
- 启动时序：CFE 初始化 image0 上下文与 DS 表完成后才 `RNR_ENABLE`，若 M9 驱动在 boot 早期/首包前做了额外写入（如 `rx_state` dump 或 wd 恢复）也可能扰动（本调查未发现 M9 驱动写过 core0 CNTXT/DS 表；见 §4.5）。
- 需要注意：`PROF=0x6000`（THR=1, IDLE=1）意味着硬件报告"无线程激活"，但更新等待中的 thread 1 应处于 sleep；`IDLE=1` + PC 扫 NOP 的组合更符合"线程 1 的上下文/唤醒状态异常、硬件调度器空闲但取指指针漂移"，而不是线程 1 在跑轮询代码。

### 2.5 对现场"忙循环"判读的结论

- 坏 boot 期间 **没有** 看到 core0 持续在某段代码内执行循环的迹象；样本横跨 code+NOP 且按驱动动作固定步进、`IDLE=1`。因此"core0 忙循环"应改写为：**core0 在首包后进入非正常 idle，`PC_STS` 采样值漂移（+351 word/TICK，mod 0x2000），THR 多为 1（UPDATE_FIFO）**。
- 真正的业务异常在 DS_TM/QM 侧：q161 push 增、pop 冻结、`PDFPTR` 与 `TV` 异常、q161 描述符 `prefetch_pd=1` 长期未清（后自行清掉但仍不恢复），以及 `UPD_FIFO_PTR` 在 134 s 后变为 `0x804`。
- 若一定要找软件"等条件"，fw0 的等待原语是 `ctx_sleep` + `CPU_WAKEUP`/BB 消息（不是寄存器自旋）。下一步应验证 core0 线程 1/2/4/5 的 CNTXT（r16/表基址）和唤醒状态，而不是继续在 PC 上推断。

---

## 3. 任务 3：RNR 核复位/重启机制与 core0 初始化

### 3.1 `RNR_REGS` 全表（`port/xrdp/gen-src/rdp_subsystem/XRDP_AG.h:15722-15792`）

| 偏移 | 名称 | 说明 |
|---|---|---|
| 0x00 | `CFG_GLOBAL_CTRL` | **EN bit0**（`XRDP_RNR_REGS_AG.c:34-49`：复位后 runner pipe 停、CPU 可访问 instruction/context memory；CPU 可 reset 或 set EN）；`DMA_ILLEGAL_STATUS` bit1；`MICRO_SEC_VAL` bits[17:8]（实测 `0x01ffe701` → MICRO_SEC_VAL=0x3e7=999，其余为 reserved 位） |
| 0x04 | `CFG_CPU_WAKEUP` | `THREAD_NUM[3:0]`，写线程号唤醒（`XRDP_AG.h:3399-3406`） |
| 0x08 | `CFG_INT_CTRL` | 中断控制 |
| 0x0c | `CFG_INT_MASK` | 中断掩码 |
| 0x30 | `CFG_GEN_CFG` | 实测 0 |
| 0x34 | `CFG_CAM_CFG` | 实测 0 |
| 0x40 | `CFG_DDR_CFG` | 实测 `0x00200380` |
| 0x44 | `CFG_PSRAM_CFG` | 实测 `0x00000826` |
| 0x48 | `CFG_RAMRD_RANGE_MASK_CFG` | — |
| 0x4c | `CFG_SCH_CFG` | 实测 `0x00000001` |
| 0x50 | `CFG_BKPT_CFG` | breakpoint 调试 |
| 0x54 | `CFG_BKPT_IMM` | — |
| 0x58 | `CFG_BKPT_STS` | — |
| 0x5c | `CFG_PC_STS` | bits[12:0] CURRENT_PC_ADDR（word 索引），bits[28:16] PC_RET |
| 0xb0 | `CFG_PROFILING_STS` | 见 §2.1 |
| 0xb4 / 0xb8 | `CFG_PROFILING_CFG_0/1` | trace 配置（host 从未写；host 源码无 `PROFILING_CFG` 写入点） |
| 0xc0 / 0xc4 | `CFG_STALL_CNT1/2` | 现场恒 0 |
| 0xc8 | `CFG_IDLE_CNT1` | — |
| 0xcc | `CFG_JMP_CNT` | — |
| 0xf0 | `CFG_METAL_FIX_REG` | — |
| 0x2b4 / 0x2b8 | `DBG_DESIGN_DBG_CTRL/DATA` | — |

> **没有 RESET/PC 写入口、没有 core0 软复位寄存器**（全表如上）。`RNR_QUAD` 侧有 `GENERAL_CONFIG.POWERSAVE_CONFIG`（quad base+0x570，`powersave_core0..3` + `time_counter`），CFE 启用了 enable_q0..q3=1/time_counter=0x20（`data_path_init.c:907-915`）；M9 运行时 q0 的 POWERSAVE_CONFIG 已被清成 0xc8（enable 位为 0），与"复位"无关。

### 3.2 正确/唯一的 core 重启序列（从 CFE、crisister、m9j 交叉确认）

1. **halt**：`GLOBAL_CTRL.EN=0`（保留 MICRO_SEC_VAL：读 `0x01ffe701` → 写 `0x01ffe700`），`wmb()`，等 `PROFILING_STS.IDLE_NO_ACTIVE_TASK=1`（crisister：最多 500×10µs；M9 Stage2：10000×1µs）。
   - 此时 `EN=0` 才能读/写真实 INST/CNTXT/MEM；`EN=1` 时读回是伪数据（`M9-stage2-board-log.md:195-203`、`bcm6858_xrdp_main.c:4363-4396`）。
2. **重装/恢复固件、上下文与表**：
   - INST（0x8000/超界 8192 words = 0x10000 内）：先全写 NOP，再写 fw words；`EN=0` 时 MBASE `mem+0x10000`。
   - CNTXT（512 words = 0x800B，`mem+0x18000`；6858 每线程 0x80B，槽位有洞：
     `reg_id[32]` 映射（`BCM6858/rdp_platform.c:106`）：`r8→0, r9→1, r10→2, r11→4, r12→5, r13→6, r14→8, r15→9, r16→10, r17→12, r18→13, r19→14, r20→16, r21→17, r22→18, r23→20, r24→21, r25→22, r26→24, r27→25, r28→26, r29→28, r30→29, r31→30`；
     硬件每线程 stride 0x80B，洞在 slot 3/7/11/…（`rdp_rnr_write_context()` `rdp_drv_rnr.c:238-253` 跳过每第 4 个目的 word）；**r16 = thread*0x80 + 0x28**（`bytePC<<16`），r14=+0x20、r12=+0x14、r11=+0x10、r10=+0x08、r9=+0x04、r8=+0x00）。
     ⚠️ 不要照搬 6856 crisister 的 `thr*0x60+(reg-8)*4 / r16=+0x20`（见 `rnr_host_bridge.S:9-23` 是 6856 约定）。
   - MEM/DS（0x4000B = `mem+0`）：CFE `rdd_init.c` 会预填 `image_0_context_set`（见 §3.3）+ `rdd_global_registers_init`（`0x2a60..0x2a7c`，其中 `0x2a64=1` 是 R1；fw `initialization_task` w6..9 会读 `0x2a64/2a68/2a70/2a78`，必须保持 CFE 的初始化值）。
   - 线程 1..10 的模块私有表由 fw 自己初始化（读 0x2a60 等全局）；host 只需提供 §3.3 的初始上下文/全局 regs/DS 表。
3. **run**：`GLOBAL_CTRL.EN=1`（保留 MICRO_SEC_VAL）。
4. **wake**：`CPU_WAKEUP`（+0x04）写线程号（1=UPDATE_FIFO、2=FLUSH、4=LAN0 … 5=LAN1/XLMAC0_1_2P5G；0..3 是 4 个基础线程 0/1/2/3? 实际映射见 `rdd_init.c:205-330` 与 `bcm6858_xrdp_main.c:4600+`）。m9j 证明：仅 EN=1 不会从 word0 取指（`M9-stage2-board-log.md:200`），必须写 `CPU_WAKEUP`。
5. 可选：恢复 `INT_CTRL/INT_MASK`、`SCH_CFG` 等。

### 3.3 CFE 对 image0 初始化了什么（可整段照抄）

`CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_init.c:177-190`（全局 regs）、`:192-370`（`image_0_context_set`）：
- `RUNNER_GLOBAL_REGISTERS_INIT`（DS `0x2a60`，8 word）：`global_regs[0..7] = {0, 1, 0, 0, 0, 0, 0, 0}` → **`0x2a64=1`**。
- 16 线程 × 32 slot 的 `local_regs[][]`（经 `reg_id` 映射 + `rdp_rnr_write_context`）：
  - thread 1 UPDATE_FIFO：r16=`0x00000548<<16`（update_fifo_read_1st_wakeup_request）；r14=`COMPLEX_SCHEDULER_TABLE|AGING_VECTOR<<16`；r12=`PD_FIFO_TABLE<<16`；r11=`UPDATE_FIFO_TABLE(0x2a40)`；r10=`BB_ID_QM_RNR_GRID|(BBH_QUEUE_TABLE<<16)`；r9=`SCHED_QUEUE_TABLE(0x1800)|(BASIC_SCHEDULER_DS<<16)`。
  - thread 2 FLUSH：r16=`0x45c<<16`；r12=PD_FIFO_TABLE；r11=AGING_VECTOR；r10=BB_ID_DISPATCHER_REORDER+(DISP_REOR_VIQ_DS_TM_FLUSH<<6)；r9=AGGREGATION_CONTEXT_VECTOR；r8=`QM_GLOBAL_CFG_AGGREGATION_CONTEXT_VALID+QM_QUEUE_DS_START/8`。
  - thread 4..10 (LAN0..6)：r16=`0x178<<16`；r12=BBH_TX_EGRESS_COUNTER_TABLE+i*sizeof；r11=BB_ID_TX_XLMACx_y|COMPLEX_SCHEDULER_TABLE<<16；r10=PD_FIFO_TABLE|BASIC_RATE_LIMITER_DS<<16；r9=SCHED_QUEUE_TABLE<<16；r8=(BBH_QUEUE_TABLE+i*sizeof)|(BASIC_SCHEDULER_DS<<16)。
  - 即 **q161（=DS_TM 第 2 个队列，entry1）由 thread 5（LAN1 / BB_ID_TX_XLMAC0_1_2P5G）调度**，其描述符更新由 thread 1（`update_fifo_read`）写 `0x1800` 表。
- `rdd_scheduling.c:180-190` 启动时写 `BUDGET_ALLOCATION_TIMER_VALUE` 并 `CFG_CPU_WAKEUP = IMAGE_0_DS_TM_BUDGET_ALLOCATION_THREAD_NUMBER`（唤醒 budget 线程）；`rdd_scheduling.c:221-260` `rdd_scheduling_scheduler_block_cfg()` 写队列描述符（`qm_queue_index - QM_QUEUE_DS_START` → 0x1800 + idx*8）与 enable 位。**host 代码只写描述符的 enable/scheduler/bbh_queue/mask/quantum/rate_limiter 字段，从不写 `prefetch_pd`**（全 CFE 树 grep `PREFETCH_PD` 只在 dump 中出现，`rdd_runner_reg_dump.c:266`）。
- 线程号枚举：`IMAGE_0_DS_TM_BUDGET_ALLOCATION_THREAD_NUMBER=0`、`UPDATE_FIFO=1`、`FLUSH=2`、`LAN0=4`、`LAN1=5`（`rdd_data_structures_auto.h:3159-3163`）；与 m9j/prof 观测的 THR 值（1=UPDATE_FIFO、5=LAN1）一致。

### 3.4 CFE 启动顺序（`data_path_init.c`）

- `:854-855`：`drv_rnr_mem_init()`（清所有 core MEM/CNTXT SRAM）+ `drv_rnr_load_microcode()`（INST 填 NOP 再加载 fw，`rdp_drv_rnr.c:138-180`）；之后各 block 初始化（会写 DS 表/上下文，`rdd_init.c`）...；`:907-915` 配置 RNR_QUAD powersave（q0..q3 enable_powersave_core=1, time_counter=0x20）；`:1755` `ag_drv_rnr_regs_rnr_enable_set(idx,1)` —— **RNR_ENABLE(EN=1) 在 block 全部初始化之后才打开**（`rdp_block_enable()`）。
- CFE 没有异常后重启 core0 的路径；异常处理是 `debug_routine`（fw word 35 trap handler，`rdd_runner_0_labels.h` + `/tmp/fw0.dis` w35..138 `rd_sr`/`trap_ret`）。

### 3.5 已有可复用的重启代码

- **M9 驱动 Stage2** `work/m9-build/.../bcm6858_xrdp_main.c:4334-4420`：halt（清 EN 并等 IDLE）→ 读真实 MEM/INST/CNTXT → 清 MEM/CNTXT（跳过洞 `(i&3)==3`）→ INST 填 NOP → EN=1 并验证。`:4430-4520` 是自写 probe fw 装载与运行；`:4560-4640` 是写 `CNTXT[0/1] r16=0x00180000` + `fw hb` 装载 + EN=1 + `CPU_WAKEUP` 唤醒，日志证明可加载任意固件并执行（`M9-stage2-board-log.md:205-225`）。
- **crisister 驱动** `vendor/crysister/.../kmod/bcm6856_natc.c:2723-2745`（`bcm6856_worker_halt_locked`：等 IDLE_NO_TASK 后写 `GLOBAL_CTRL=0x0102bb00`）、`:2794-2850`（`bcm6856_worker_load_fw_locked`：写 BKPT/SCH/DDR/PSRAM CFG、清/填 INST、清 MEM/CNTXT/PRED）、`:2950-2960`（`GLOBAL_CTRL=0x0102bb01` + `CPU_WAKEUP=0`）以及 `bcm6856_natc.h:45-46,257-261,273-280`。这些针对 6856 的寄存器常量值（0x0102bb00/01）与 6858 不同（6858 实测 `GLOBAL_CTRL=0x01ffe701`，且 `XLMAC→RNR` 的 PC 单位/CNTXT 布局不同），**只可复用流程，不可照抄常量**。
- 本任务查到的 dmesg/日志中，lead 至今只试过 `CPU_WAKEUP`（各 task）、QM enable/disable、group 重写、PDFIFO 写只读、`btxrst 0x7fff`，**从未做过 `GLOBAL_CTRL.EN=0` 的 core0 halt+restart**（日志中没有 `GLOBAL_CTRL -> 0x01ffe700` 或重启序列；`m9j` 是 Stage2 探针时做的，不是 Type B 现场恢复）。

---

## 4. 任务 4：DSTM 0x1800 / 0x2a28、DS 表与 q161 PDFIFO 语义

### 4.1 `DS_TM_SCHEDULING_QUEUE_TABLE`（0x1800..0x1cff，160 项×8B）与 q161

- 地址/大小：`IMAGE_0_DS_TM_SCHEDULING_QUEUE_TABLE_ADDRESS=0x1800`（`rdd_runner_defs_auto.h:52`）；dump 表 `"DS_TM_SCHEDULING_QUEUE_TABLE" 160`（`rdd_runner_reg_dump_addrs.c:1069`）。q160 起映射：index = q - 160；**q161 → entry1 = 0x1808**（`rdd_runner_defs_auto.h:135` FIRST_QUEUE_MAPPING=0xa0；`rdd_scheduling.c:239` 用 `qm_queue_index - QM_QUEUE_DS_START`）。
- 描述符（`rdd_data_structures_auto.h:461-491`）：byte0 位 `[7]=rate_limit_enable, [6]=block_type, [5]=prefetch_pd, [4]=enable`（其余为保留/跨字节字段）；后续 `bbh_queue_index:6, scheduler_index:8, queue_bit_mask:8, rate_limiter_index:8, quantum_number:8, deficit_counter:16`（共 8B）。
- 现场核验（`m9w10-t1_full.log:1061`，15.55 s，读法是 LE readl 原始字）：
  ```
  DSTM 1800: 01040410 00000100 | 01010130 00000100 | 01020210 00000100 | 01030310 00000100 | 01000010 00000100 | 01050510 00000100 | 01060610 00000100
  ```
  entry1 首字节 `0x30 = enable(bit4)+prefetch_pd(bit5)`。所有条目第二 word `00000100`；好 boot 对照 entry1 首字节 `0x10`（`prefetch_pd=0`，`M9-stage3b-rx-results.md:52`）。135.05 s 后（lead 实验后）`m9w10-t1_full.log:3357` entry1 变为 `0x01010110`（prefetch_pd 被清），但停摆未恢复。
- `prefetch_pd` 语义：调度描述符上的"PD 已预取"软件位（fw 内部状态机用），**只有 runner fw 写**（host 无写点；fw `update_fifo_read`/调度更新路径会改描述符，`/tmp/fw0.dis` w338..499 有对表项的 RMW）。它长期为 1 说明 fw 停在/泄漏了 pre-fetch 状态，但不单是根因（清掉仍停摆，好 boot 手写 0x30 无副作用）。

### 4.2 DS 地址↔名称速查（CFE `rdd_runner_reg_dump_addrs.c`，与 `rdd_runner_defs_auto.h` 的 old layout 一致）

| 地址 | 名称（old layout，CFE image0 用） | 关键点 |
|---|---|---|
| 0x0000 | `DS_TM_PD_FIFO_TABLE`（320B） | fw/PD FIFO 表 |
| 0x1200 / 0x1340 | `DS_TM_TM_FLOW_CNTR_TABLE` / `BASIC_RATE_LIMITER_TABLE` 等（old 布局，见 `bcm6858_ds_old` `bcm6858_xrdp_main.c:1852`） | **M9 驱动里 `bcm6858_ds_layout` 区分 old(CFE-stock)/new(M8-rdd)**（:1858-1875） |
| 0x1800 | `DS_TM_SCHEDULING_QUEUE_TABLE`（160×8B） | q160..319；q161→0x1808 |
| 0x1d00 / 0x1d40 | TM flow counter / `BBH_TX_EGRESS_COUNTER_TABLE`（8 项） | — |
| 0x1e00 | `BASIC_SCHEDULER_TABLE_DS`（32 项） | — |
| 0x2800 | `RUNNER_PROFILING_TRACE_BUFFER`（128 项） | trace 从未启用 |
| 0x2a00 | `DS_TM_TM_ACTION_PTR_TABLE`（17 项×2B） | — |
| 0x2a22 | `BUDGET_ALLOCATION_TIMER_VALUE`（2B） | 现场 `DSTM 2a00` 行 word8(0x2a20)=`0000c802`（LE 字节 02 c8 00 00，故 0x2a22..0x2a23 读作 0）；仅作地址定位参考 |
| 0x2a24 | `DS_TM_BB_DESTINATION_TABLE`（2B） | — |
| 0x2a26 | `DS_TM_SCHEDULING_GLOBAL_FLUSH_CFG`（1B） | fw w339 读 |
| 0x2a27 | `SCHEDULING_FLUSH_GLOBAL_CFG`（1B） | — |
| **0x2a28** | **`DS_TM_BBH_TX_QUEUE_ID_TABLE`（2 项×4B）** | `bytes_in_bbh:24 / queue:8`（`data_structures_auto.h:1135-1156`）；现场 word 0x2a28=0x002c0300（LE）→ BE 0x00032c00 → **bytes_in_bbh=0x32c=812, queue=0**；135 s 后 0x00440600 → **0x644=1604**；t3 为 0x00720300 → 0x372=882。**动态计数器，非配置** |
| 0x2a30 | `DS_TM_FLUSH_DISPATCHER_CREDIT_TABLE`（4B） | 现场 0 |
| 0x2a3c | `TASK_IDX`（4B） | — |
| 0x2a40 | `UPDATE_FIFO_TABLE`（8 项） | thread 1 的 r11 基址；fw w340 `ld.w r8,[r11]` |
| 0x2a60 | `RUNNER_GLOBAL_REGISTERS_INIT`（8×4B） | CFE 写 `global_regs[1]=1` → 0x2a64=1；fw boot 读 |
| 0x2a80 | `DS_TM_SCHEDULING_FLUSH_VECTOR`（5×4B） | fw w411-451 处理（现场值 `0x0000a000` 在 +0x14? 见下） |
| 0x2a94 / 0x2a95 | `SRAM_DUMMY_STORE` / `DS_TM_FIRST_QUEUE_MAPPING`（1B=0xa0=160） | fw w338 读 0x2a95 |
| 0x2aa0 / 0x2ac0 | AGING_VECTOR / AGGREGATION_CONTEXT_VECTOR（5×4B） | — |
| 0x2c00 | `DS_TM_BBH_QUEUE_TABLE`（8 项×8B） | 现场 `DSTM 2c00: 00280000 0b220200 00240400 ...` |

> 注意：M9 驱动的 `bcm6858_m9w10_dstm()` 打印的是 `${base}:` 后连续 word（LE `readl`），dump 的 `2a00` 行含 0x2a00..0x2a2c（12 word），所以 0x2a28 在该行倒数第 2 word；`2a80` 行含 0x2a80..0x2a9c（8 word）。`m9w10-t1_full.log:1067` 显示 `2a80` 行第 6 word（0x2a94）=`0000a000`? 实际看输出：`DSTM 2a80: 00000000 00000000 00000000 00000000 00000000 0000a000 00000000 00000000` → offset 0x2a94 = 0x0000a000（LE 字节 00 a0 00 00 → 0x2a95=0xa0=160 ✓，即 FIRST_QUEUE_MAPPING=160，正确）。

### 4.3 q161 的 QM/DQM 寄存器与"PDFIFO / PDFPTR"含义（M9 驱动 `bcm6858_xrdp_main.c:3051-3068`）

`M9W10 STAT` 打印的各字段来源（`qm = xrdp + 0x100000`，`dqm = xrdp + BCM6858_DQM_BASE_OFF`）：
- `push/pop`：`dqm+0x1c / dqm+0x20`（DQM 全局 NUM_PUSHED/NUM_POPPED 计数）；
- `PDFPTR`：`readl(qm + 0x6000 + q*4)` —— QM 每队列（q）的 PD-FIFO 指针寄存器（q161 实测 0x00000901→0x00000800→0x00000804 的变化见日志）；
- `TV`：`readl(qm + 0x2000 + q*8)` 与 `+4` —— QM 每队列的两项计数/阈值（如 `7/732`、`37/2646`、`312/19374`）；
- `DQMS`：`readl(dqm + 0x7b4 + q*4)`；`hd/tl`：`readl(dqm + 0xfb4 + q*8)` / `+0xfb8 + q*8`（DQM 每队列头/尾指针：q161 现场 `hd=110484 tl=110504` 冻结/随后 `hd=110512 tl=111760`）；
- `NOTEMPTY/POPRDY`：`readl(qm + 0x70 + (q>>5)*4)` / `readl(qm + 0xa0 + (q>>5)*4)`，q161 在第 5 word（bit1）→ 值 2；
- `UPD0`：`readl(qm + 0x6500)` —— QM 组 0 的 update-fifo 指针（好 boot `0x00020b05`，坏 boot 大部分 `0x00020b05`，134.4 s 后变 `0x00000804`）；
- `M9Z5` 还打印每队列 `QCTX`(qm+0x800+q*4)、`DV`(qm+0x3000+q*8)、`SZ/CFGA/CFGB/PTOK/PTOKN/POPTOK/POPN`（dqm+0x1fb4+q*32 起）等。

**语义结论**：`PDFPTR` 是 QM 队列 PD FIFO 的指针/状态字（不是 host 可直接推进的配置）；正常 boot 其 WR/RD 平衡循环（`M9-stage3b-rx-results.md:52`），停摆时冻结在 `WR=8/9, RD=0`，且 `TV` 持续增长、`POPRDY/NOTEMPTY=2`、`hd` 冻结。这与"q161 的调度/消费线程（thread 1 更新 + thread 5 LAN1 调度）不再推进"一致。注意 `qm+0x6000`/`0x6500`/`0x2000` 等寄存器在 CFE 的 `XRDP_QM_QUEUE_*`/`QM_*` 头里可查到正式名字（`port/xrdp/gen-src/.../XRDP_QM_QUEUE_REGS_AG.h` 等），本调查未逐一展开（不影响结论）。

### 4.4 q161 的两条链路（为什么 core0 卡会影响它）

- QM 把"队列 q 有新包/PD 状态变化"写入 `UPDATE_FIFO_TABLE`（0x2a40）并唤醒 core0 **thread 1**（`update_fifo_read`）；
- thread 1 在 `update_fifo_read` 里解析更新、更新 `0x1800` 队列表（q161→0x1808）的 `prefetch_pd`/deficit 等，并给 QM/调度器发 `bb_msg`；thread 5（LAN1）随后按调度器描述符把 q161 的 PD 从 BBH TX1 发出并在 QM 侧 pop。
- 坏 boot 表现为：thread 1 的 update_fifo 消费停止/上下文异常（`UPD0`/`PDFPTR` 异常，q161 descriptor `prefetch_pd` 滞留），thread 5 不再 pop；host 继续 push 使 `NUM_PUSHED` 增、`TV` 增、`hd` 冻结。**这与"先坏在 core0 thread 1（UPDATE_FIFO）或 DS_TM/update-fifo 同步，导致 q161 调度冻结"一致**，但静态分析无法单凭 PC 证明哪一步先坏。

### 4.5 old/new 布局差异与当前 M9 驱动

- `bcm6858_xrdp_main.c:1852-1875` 定义 `bcm6858_ds_old`（CFE-stock-fw）：`mem0 schedq 0x1800, basic 0x1e00, bbhq 0x2c00, mem2 flow 0x1200, thresh 0x1340, g4 pdfifo 0x1640, upd 0x15c0, g5 pdfifo 0x1680, upd 0x1600`；`bcm6858_ds_new`（M8-rdd-fw）：`mem2 flow 0x1e00, thresh 0x2340, g4 pdfifo 0x2480, upd 0x23c0, g5 pdfifo 0x24c0, upd 0x2400`。**当前板上运行 CFE stock image0（old 布局）**；M9 驱动这些地址常量只用于解释 dump，不写 runner 表（确认：driver 没有 core0 DS/CNTXT/INST 写入，仅 Stage2 探针路径写；M9W10 恢复实验也只写 QM/DQM/BBH/RNR 寄存器和 `wake`）。
- 若要换用 `port/.../runner_fw_0.c`（new fw）必须同时调整所有 DS 表地址/布局，且 CFE 的 old 布局表不会被自动迁移——高风险，见 §5。

---

## 5. 任务 5：可试修复（按可行性排序）

> 共同前提：**core0 停机/重初始化不能与 host 的 RNR 寄存器写并发抢步**；EN=0 后先等 `PROFILING_STS.IDLE=1` 再写 CNTXT/MEM/INST。现有 `rw`/`wake` 命令一次只做一件事，且脚本 `devmem` 在 wedge 检测瞬间很难原子完成多步；实验 1 可用 shell 顺序写，实验 2 建议做进驱动。

### 修复 1（最可行，零代码）：wedge 时做 `EN=0 → EN=1` 软停/重启并重发所有线程 wake

- 做法（在坏 boot 现场，`/sys/kernel/debug/bcm6858_rx_state`）：
  1. 先记录现场（可选 `echo wdump > ...`）。
  2. 停机：`echo "rw 0 0 0x01ffe700" > /sys/kernel/debug/bcm6858_rx_state`（保留 MICRO_SEC_VAL，只清 EN；**不要写成 4 个数字**）。等 ~0.1–1 ms；`rw` 命令本身不回读，可用 `cat /sys/kernel/debug/bcm6858_rx_state` 的 `M9Z5 ... RNR c0 GCTRL=01ffe700`（或 `echo wdump` 输出）确认 EN=0。
  3. 再启：`echo "rw 0 0 0x01ffe701" > ...`。
  4. 依次 wake：`echo "wake 0 1"`、`wake 0 2`、`wake 0 4`、`wake 0 5`（若需 budget 线程再加 `wake 0 0`；m9j 证明写 CPU_WAKEUP=thread 会真正调度对应线程）。
  5. 观察 1–2 个 TICK 的 `m9z4 TICK`/`M9W10 STAT[cmd]`：PC 是否回到稳定 0x115、PROF 是否回 `0x16000`（THR=5, IDLE=1）、q161 `pop` 是否恢复。
- 依据：`XRDP_RNR_REGS_AG.c:34-49` 明确 EN 可 reset/set；m9j 已证明 EN=1+`CPU_WAKEUP` 可把线程从上下文 r16 启动；现场从未试过这条路径（只试过 wake）。
- 风险：低（不写表/不重装固件）。若 core0 线程上下文未损坏，这应直接恢复；若上下文已坏（更可能），EN 重启只会让 PC 回到上下文指定位置后继续异常——这一步也能给出判定信息（PC 是否回 0x115/0x13c、THR 是否回 5）。

### 修复 2（推荐的主方案）：驱动加入 boot 快照 + wedge 原子恢复（halt → 恢复 CNTXT+关键 DS/global regs → EN=1 → wake）

- 做法（改 `bcm6858_xrdp_main.c`，加 debugfs 命令如 `c0snap`/`c0restore`；或复用自动恢复路径）：
  1. **boot 时（netdev up 前，首次 TX 前）**：对 core0 halt（`EN=0`，等 IDLE），读真实 `MEM[0x0000..0x3fff]` 与 `CNTXT[0x0000..0x07ff]` 存入内核内存；校验：`0x2a64==1`、`CNTXT[t1]+0x28` 的 bytePC==`0x0548<<16`（word 338）、`CNTXT[t2]+0x28==0x045c<<16`、`t4..t10` 的 r16==`0x0178<<16`、`0x1808==0x01010110`（好 baseline）、`0x2a28` 记录初值；然后 `EN=1` 并按需写 `CPU_WAKEUP`（CFE 已启动，一般不用重 wake，m9j 的 thread 2..10 已在睡）。
     - 注意读法：`EN=1` 时读 RNR MEM/CNTXT 是伪数据（驱动注释 `bcm6858_xrdp_main.c:4363` "Read real memory contents while halted (EN=1 reads are pseudo-data)"），**快照必须先 EN=0**；m9i 看到 CNTXT 全 0 是因为 Stage2 S2-2b 自己清空了 MEM/CNTXT（`M9-stage2-board-log.md:195`），不是硬件在 EN=0 时清零。仍建议第一次先做"只读快照并与 CFE 期望值比对"确认；若不符则不要依赖快照，改为按 CFE `image_0_context_set`（§3.3）重建。
  2. **wedge 检测点**（M9W10 watchdog：`push` 增、`pop` 连续 5 读不增）：halt（EN=0，等 IDLE）→ 恢复快照 CNTXT（跳过洞 `(idx&3)==3`）与 MEM 中 `0x2a60..0x2a7c`、`0x1808=0x01010110`、`0x2a28` 合理值 → `EN=1` → 按 `wake 0 1/2/4/5` 唤醒 → 观察。
  3. 若恢复后仍不解，可再做"重载 CFE fw0 + 按 §3.3 重建上下文/全局 regs"（驱动已有 Stage2 的 INST 加载代码）。
- 依据：`rdd_init.c:177-370` 给出完整初始值；本报告 §3.2 CNTXT 布局与 `0x1808`/`0x2a60` 语义；m9j 已证明 halt→写 CNTXT→EN=1→wake 的可行性。
- 风险：中。snapshot/restore 必须整段原子执行（否则 host 读/写与 fw 竞争）；恢复窗口内其他 core/BBH 仍在跑，需在 TX/TX 队列静默或确认 IDLE 时做；回写 `0x1808` 的 `prefetch_pd` 需评估与 fw 状态机一致性。

### 修复 3（低风险、建议立刻做，配合 1/2）：启动顺序/首包前自检 + 干净初始 DS_TM

- 做法：
  1. netdev up 前等 core0 `PROFILING_STS` 连续 N 次 `IDLE=1, THR=5` 且 `PC_STS` 稳定（好 boot 6 s 后 TICK 稳定 0x115；先确认 baseline）。若 boot 早期 PS 因 probe/dump 波动，不要立即 TX。
  2. 首包前检查 q161 表项 `0x1808` 和 `0x2a28`：若 `0x1808` 的 `prefetch_pd=1`，写回 `0x01010110`；`0x2a28` 若为异常大值写 0（注意当前只是推测；lead 已单试清 `0x1808` 无效，所以这只作为组合前奏，不单独依赖）。
  3. 首包前检查 `UPD_FIFO_PTR`（`qm+0x6500`）与 q161 `PDFPTR`（`qm+0x6000+161*4`）是否在合理/平衡范围；异常则不使能 TX 并重试初始化。
  4. 缓解：TX 侧一次只允许 1 帧在途（等 DQM pop 确认再发下一帧）+ 首帧丢弃式预热（warm-up 帧）把首次调度/update-fifo 交互走完；若预热后 wedge 则恢复流程介入。**注意**：m9w8 的 200 ms keepalive 未降低失败率，说明仅靠重发不够；但"首包前预热+单帧在途"减少首个竞争窗口仍是低风险可测项。
- 依据：bad boot 停在首个 TX 后（t1 12.48 s 首个 TICK 仍 0x274，14.65 s 0x1b1）；首个 TX 前后是唯一触发窗口；`0x1808`/`0x2a28` 是 fw 动态状态（§4）。
- 风险：低-中（只影响启动时序/xmit 并发度；性能下降可后续放开）。

### 修复 4（中期）：修改/替换 runner image0 固件（rnr-asm 重编或换 new fw）

- 做法：
  1. 用 `rnr-asm.py` 反汇编/重编 CFE `runner_fw_0.c`（或直接用 `port/xrdp/.../runner_fw_0.c` 的 new 固件），在 `update_fifo_read`/调度更新路径对 `prefetch_pd` 加兜底清除、对 `ctx_sleep` 唤醒增加超时自检，或修正异常场景下的描述符状态。
  2. 若换 new fw：必须同时把 M9 驱动/CFE 的 DS 表布局从 `bcm6858_ds_old` 切到 `bcm6858_ds_new`（§4.5），并让所有 DS 初始化（`rdd_init.c` 的表地址、`rdd_scheduling.c`、`rdd_runner_defs_auto.h` 对应 new 布局）一致；**CFE 初始化仍按 old 布局写表**，所以不能在 CFE 不动的情况下只换 image0。
  3. 用 M9 驱动 Stage2 的 INST 装载路径在 boot 时带内加载新 fw（已有 `bcm6858_rnr_hb_fw` 范例），或替换 CFE 的 `firmware_bin`（需重刷 CFE/启动链，风险高）。
- 依据：ISA 工具、源码、加载链均已具备；板上已用 Stage2 成功加载并执行自写 fw（m9j）。
- 风险：高（需要完整好/坏 boot 回归、CFE 启动链若改要 TFTP/写 flash 验证；DS 布局切换牵涉全系统）。

### 修复 5（备选/绕行）：host 侧绕开 q161/DS_TM 路径

- 思路：把 TX 从 "QM q161 (BBH TX1)" 改走另一队列/直接 BBH/XLMAC 路径，或在 kernel 中彻底串行化且首包前做完整 core0 状态校验；也可只做"检测到坏 boot（首包后 1 s 内 q161 pop 不增）→立即触发修复 1/2 的 core0 重置"而不是等恢复。
- 依据：Type B 只在 q161/DS_TM 路径出现；core1/2 正常。
- 风险：中-高（改变数据路径，需重新验证 netdev 性能/BBH 配置/CPU_TX ring 语义）。

### 不推荐的尝试

- 只写 `QM enable/disable`、group 重写、`PDFIFO 写`、`btxrst 0x7fff`：现场已试无效（`M9-stage3b-rx-results.md:52`），静态看这些不触及 core0 上下文/DS_TM 更新路径。
- 继续只读 `PC_STS` 推断循环：已证明 PC 在 idle 下不是可靠执行位置，容易误导；应看 `PROFILING_STS`（IDLE/THR）+ CNTXT + DS 表 + QM 指针。

---

## 6. 仍需上板验证的清单

1. 坏 boot 时 `EN=0`（`rw 0 0 0x01ffe700`）读 CNTXT/MEM 真值是否等于 CFE 初始化值（尤其 t1 r16=0x0548<<16、t2 0x045c<<16、t4..10 0x0178<<16、`0x2a64=1`、`0x1808`、`0x2a28`）；若 CNTXT 已被清零或错位，则 "重放 CFE 上下文" 比 "恢复快照" 更必要。
2. 修复 1 的 `EN=0→EN=1+wake` 是否能把坏 boot 的 `PC_STS` 拉回稳定 0x115、`PROF` 拉回 `0x16000`（THR=5），以及 q161 pop/PDFPTR 是否恢复。
3. 坏 boot 时 `PROFILING_STS`、`UPD_FIFO_PTR`、q161 `PDFPTR/TV` 的高频采样（20 ms 级）以确定"thread 1 卡"和"q161 pop 停"的先后顺序。
4. 修复 3 的"首包前预热/单帧在途"是否降低 Type B 发生率（需要 ≥8 次冷启统计）。
5. 若走修复 4，先在好 boot 上验证 new fw + new DS layout 的 RX/TX 全链路，再上坏 boot 统计。

---

## 7. 二期补充：M8 对照、唤醒机制、q161 pop 条件与修复更新

> 二期只做静态对照（M8 文档/日志、M8 probe 源码、CFE 全树），未上板。日志简称：`t1`=`/tmp/m9w10-t1_full.log`（坏）、`t2`=`/tmp/m9w10-t2_full.log`（好）、`t3`=`/tmp/m9w10-t3_full.log`。

### 7.1 M8 为什么没有记录 Type B（对照结论）

1. **M8 的 TX 路径与 M9 不同，没有走 CPU_TX ring → q161 → DS_TM 调度器**：
   - M8 probe 的 netdev TX 是 `xrdp_m3_tx_frame_port()`（`port/xrdp/xrdp_m3_probe_main.c:2019-2071`），在 `:2052` 调 `drv_qm_cpu_tx((uint32_t *)&desc, QM_QUEUE_CPU_TX_EGRESS, 0, 0)`（`QM_QUEUE_CPU_TX_EGRESS=257`，即 QM group 4 的 CPU TX egress 队列；`drv_qm_cpu_tx` 定义 `port/xrdp/gen-src/rdp_subsystem/rdp_drv_qm.h:240`）。
   - CFE 自己的以太网驱动也一样：`dev_bcm63xx_eth_impl3.c:833-887` 的 `bcm63xx_impl3_ether_write()` 在未定义 `CPU_TX_RING_COPY` 时走 `rdd_cpu_tx_set_packet_descriptor()+drv_qm_cpu_tx(..., QM_QUEUE_CPU_TX_EGRESS, 0, 0)`（`first_level_q = QM_QUEUE_INDEX_DS_FIRST + active_tx_port`）；只有 `CPU_TX_RING_COPY` 才调 `cpu_tx_ring_copy_and_transmit()`。
   - 而 M9 驱动走的是 **CPU_TX ring**（`bcm6858_xrdp_main.c:2312-2450` 写 mem2+0x1380 slot 并写 core2 `CPU_WAKEUP=3`）→ QM q161 → QM group 0 → core0 DS_TM → BBH TX1。这是 M9 新增路径，M8 的 TX 通过记录不覆盖它。
2. **M8 的旧 “hang” 是另一个问题（RX/UBUS），不是 Type B**：`docs/plans/M8-harness.md:404`、`docs/plans/M8-xrdp-data-plane.md:48`、`docs/plans/M8-netdev-phy.md:52` 记录 p134–p138 的 “DQM popped 冻结、q268 PDFIFO wr=8 rd=0、无 RX/auto-reply” 根因是 `skip_ubus_reconfig=1` 未恢复 RQ0..3 UBUS decode window；p140 默认 `xrdp_power_reset()+bcm_ubus_config()` 修复，p141 A/B 精确复现（`M8-harness.md:16`）。**症状表面相似（DQM 冻结、PDFIFO 8/0），根因是 UBUS，不是 DS_TM/core0**；同时提醒 `xrdp_power_reset()` 会清 RQ0..3 窗口，顺序敏感。
3. **M8 用的是 new fw0 + new DS 布局 + `data_path_init()` 完整初始化**，与 M9 的现场不同：
   - M8 probe 链 `port/xrdp/gen-src/objects.mk` 的 GPL 对象（`rdd/rdd_init.o`、`rdd/rdd_scheduling.o`、`rdp_subsystem/data_path_init.o`、`runner_fw_0..4.o`、`rdp_drv_rnr.o`、`rdp_cpu_ring.o` 等），并在 `xrdp_m3_probe_main.c:9834` 调 `data_path_init(&ctx.dpi)`；其 fw0 是 new（8192 words，**913 非 NOP**，md5 `1180236f…`），DS 布局 `bcm6858_ds_new`（mem2 flow 0x1e00/thresh 0x2340、g4 pdfifo 0x2480/upd 0x23c0、g5 pdfifo 0x24c0/upd 0x2400）。
   - M9 驱动不调 `data_path_init`，沿用 **CFE stock old fw0**（8192 words，**444 非 NOP**，md5 `77c77fa6…`）+ CFE 写的 old 布局表（flow 0x1200/thresh 0x1340…，`bcm6858_ds_old`），M9 只补 QM g4/g5、q161 描述符、LPORT 等。M8 结果不能外推到 “CFE old fw0 + ring/q161” 组合。
4. **M8 样本次数少且有一次性冷启卡死**：p174–p178 的通过点（`docs/plans/M8-stageB-netdev-results.md:18-26, 35-39`）；p178 首次冷启 17.7 s 输出中断、重试成功、无 panic/Oops、原因未定位（`:65`，`M8-WRAPUP.md:24`）；DP3b p179 代码已构建未板测（`M8-WRAPUP.md:14, 31`）。M8 缺乏统计能力，且 “ping 5/5” 还受 fw4 reject、LAN2/3 无链路等干扰，不能当 Type B 反证。

### 7.2 唤醒机制与 core0 thread1

**寄存器层**

- 6858 `CFG_CPU_WAKEUP`（core base+0x04）：`THREAD_NUM[3:0]`（`port/xrdp/gen-src/rdp_subsystem/XRDP_AG.h:3399-3406`）。写线程号即给该 core 的该 task 置 wake；m9j 实测 `CPU_WAKEUP=1` → core0 thread1 从 CNTXT.r16 的 bytePC 0x548 起跑（`M9-stage2-board-log.md:215`）。没有别的 “启动某线程/让 core 取指” 写口（`RNR_REGS` 全表见 §3.1）。
- `RNR_QUAD`（quad base+0x70）`CFG_SCH_CFG` 可设 TM 表（0x1800）与 DS 表基址；上板 `SCH=0x00000001`（t1:1103），`GLOBAL_CTRL=0x01ffe701`。
- 现场 core0 `INTC=0、INTM=0、WK=0`（t1:1103、t1:1499 等）→ 坏 boot 时没有 pending wake / 异常中断。

**QM group 0 → core0 thread 1**

- CFE `data_path_init.c:1536-1576` 配 QM runner group：`if (p_dpi_cfg->dpu_split_scheduling_mode)` 分支把 DS 拆成 group 0（q160..207）+ group 10（q208..255）；板上实际走 **else 分支**（`:1562-1576`）：`group0: start_queue=QM_QUEUE_DS_START(160), end_queue=QM_QUEUE_DS_END(255), pd_fifo_base=IMAGE_0_DS_TM_PD_FIFO_TABLE>>3, upd_fifo_base=IMAGE_0_UPDATE_FIFO_TABLE>>3(0x2a40>>3), rnr_bb_id=get_ds_tm_rnr_id(...)=0, rnr_task=IMAGE_0_DS_TM_UPDATE_FIFO_THREAD_NUMBER(1), rnr_enable=1`。
- 上板实测 `M9Z5[m9w10] QM g0 RNRC=00010100(bb=0 task=1 en=1) QCFG=00ff00a0(start=160 end=255) PD=00000000(base=0x0 size=0) UPD=00002a40(base=0x2a40 size=0)`，坏/好 boot 相同（`t1:1073`、`t2:1130`）；`g1 RNRC=00000000(en=0)`（`t2:1131`）。**q161 在 group 0 内，其状态变化只能触发 core0 thread1（UPDATE_FIFO）的唤醒**，不能直接唤醒 thread5/thread2/thread4。
- 启动期 host 侧 wake：`rdd_scheduling.c:137-143` wake thread2（FLUSH），`:162-192` wake thread0（BUDGET）；`rdd_init.c:645-647` `#ifdef CPU_TX_RING` 调 `ag_drv_rnr_regs_cfg_cpu_wakeup_set(get_runner_idx(cpu_tx_runner_image), IMAGE_2_CPU_IF_2_CPU_TX_EGRESS_THREAD_NUMBER)`（core2）；CFE 中**没有**对 core0 的 CPU_WAKEUP 写；M9 驱动只在 `stage3_send_arp` 写 core2 `CPU_WAKEUP=3`（`bcm6858_xrdp_main.c:2414-2416`，宏 `:207`）。
- 运行期 core0 线程在 `ctx_sleep mask,resume` 上等 `bb` 消息/事件（fw0：thread1 `ctx_sleep 0x054c,7` w390；thread5 `ctx_sleep 0x178,7` w196/202/206/209/213/218/221；thread2 在 w332/335）——**不是自旋轮询**。这与 §2 “PC 扫过 NOP+代码区、IDLE=1” 一致：坏 boot 更像 wake/上下文/调度状态错乱，而不是在某个 flag 上死等。

**好/坏 boot `PROFILING_STS` 对照（新证据）**

| 时刻 | 好 boot t2 | 坏 boot t1 |
|---|---|---|
| 3.44 s（`RXPROBE[pre]`） | core0 `PC=0x15ec PROF=0x00016000`（THR=5, IDLE=1）（`t2:895`） | core0 同值 `PROF=0x00016000 PC=0x15ec`（`t1:895`） |
| 16.2 s（`M9Z5[m9w10] RNR c0`） | — | `PC=0x1b0d PROF=0x00006000`（THR=1, IDLE=1）（`t1:1103`） |
| 20.96 s | `PC=0x274 PROF=0x00016000`（THR=5）（`t2:1160`） | `PC=0x350 PROF=0x00006000`（THR=1）（`t1:1241`） |
| 34.74 / 37.18 / 80.32 s | `PC=0x274 PROF=0x00016000`（THR=5）（`t2:1601`） | `PC=0x870 / 0xdf5 / … PROF=0x00006000`（THR=1）（`t1:1554`、`t1:1678`） |

- 解码：`0x16000` → `CURR_THREAD_NUM=5, IDLE_NO_ACTIVE_TASK=1`；`0x6000` → `THR=1, IDLE=1`；`0xe000` → THR=3（core2）。thread 号：`BUDGET_ALLOCATION=0, UPDATE_FIFO=1, FLUSH=2, LAN0=4, LAN1=5`（`CFE .../rdd/rdd_data_structures_auto.h:3159-3163`）。
- 结论：**坏 boot 3.44 s 与好 boot 完全一致（THR=5）；分叉发生在首个/早期 TX 之后（14.6–16.2 s）：THR 5→1，随后 PC 随读取动作漂移**。故障锁定在 “首包触发 q161 → QM 唤醒 core0 thread1 → thread1 处理 update fifo / 返回” 这一段。
- 注意：`M9Z5` 打印的 `IDLE=0` 是 `CFG_IDLE_CNT1` 计数器口径，不是 `PROFILING_STS.IDLE_NO_ACTIVE_TASK`；`RNR16 ... q0c1 PROF=0x6000` 是 **core1**（不是 core0）。

### 7.3 q161 “pop” 的完整条件链（静态 + 现场）

1. **host 填 ring**：M9 `bcm6858_stage3_send_arp` 写 mem2+0x1380 的 16B slot（valid=w0 bit31, `first_level_q=161`），轮询 valid 是否被清；未被消费才写 core2 `CPU_WAKEUP=3`。M8 不走这里。
2. **core2 thread3 消费 ring**：CFE fw2 thread3（`/tmp/fw2_cfe.dis` w94..）轮询 ring（`ld.d r20,[r8]`、`bclr r20,31`、读 ring/表），组包后 `bb_msg` 给 QM/BBH，实现 `DQM NUM_PUSHED++` 与 q161 PDFIFO WR 增加。坏 boot 此步仍在工作（push 持续增，`t1:1053/1499`）。
3. **QM group 0 唤醒 core0 thread1**：q161 属于 group 0（160..255），QM 写 update fifo 并唤醒 `rnr_bb_id=0, rnr_task=1`（thread1）。坏 boot `QM g0` 配置正确但 `WK=0`（无 pending wake）。
4. **thread1 处理 update fifo，回写 DS_TM 描述符**：fw0 `update_fifo_read`（0x0548 = word 338 起）：读 `DS_TM_FIRST_QUEUE_MAPPING 0x2a95=0xa0(160)`（w338）、`SCHEDULING_GLOBAL_FLUSH_CFG 0x2a26`（w339）、`ld.w r8,[r11]`（`r11=UPDATE_FIFO_TABLE 0x2a40`，w340）……RMW `DS_TM_SCHEDULING_QUEUE_TABLE 0x1800`（q161=`0x1808`）的 enable/prefetch_pd/deficit 等，向 QM `bb_msg` 回执（w386/499），末尾 `ctx_sleep 0x054c,7`（w390）。**`prefetch_pd` 只在这里被写**；坏 boot `0x1808=0x01010130`（prefetch_pd=1 滞留）且 `UPD0` 从 `0x00020b05` 变 `0x00000804`（`t1:1499` 之后）→ thread1 的 “预取→发送→清位” 状态机未闭环/上下文错乱，update fifo 指针也坏。
5. **TM action 表 + thread5 调度出队**：CFE `rdd_init.c:664-678` 设 `DS_TM_TM_ACTION_PTR_TABLE(0x2a00) = [0]=basic_scheduler_update_dwrr(0x44c), [1..15]=scheduling_action_not_valid(0x350), [16]=scheduling_update_status(0x2c8)`（现场 DSTM `2a00: 50034c04 ...` 吻合）；thread5（LAN1，入口 `0x178`）按 `0x1800` 描述符把 q161 PD 送 `BB_ID_TX_XLMAC0_1_2P5G`（fw0 w192 `bb_msg r20,r11,r18,b14=1,b13=0,cmd=0x01`）并回发 QM 触发 pop（`DQM NUM_POPPED++`、`PDFIFO RD` 前进）。thread5 上下文由 CFE `rdd_init.c:192-370` 预置（r8/r9/r10/r11/r12 表基址等）。
6. **结论（pop 恢复的充要条件链）**：`host 填 ring` ∧ `core2 thread3 push` ∧ `QM group0 → core0 thread1 唤醒正常` ∧ `thread1 上下文/update fifo/描述符状态正常` ∧ `thread5 被调度`。坏 boot：1/2 正常、3 配置正确但 `WK=0`、4/5 卡住（`PROF THR=1`、`0x1808 prefetch_pd=1`、`UPD0` 坏）→ 卡在 **core0 thread1 被唤醒后的上下文/状态**（不是 host 没 push、不是 QM group 没配、不是 BBH_TX1 事故）。

### 7.4 修复清单更新（在 §5 基础上按二期证据重排）

> 二期证据把修复范围收窄到 “core0 thread1 被唤醒后上下文/状态错乱”；判定性实验 = 仅 EN 软重启，失败再完整 CNTXT/MEM 恢复。

1. **Top 1（两步实验，先轻后重）**：
   - 1a：楔死时仅 `EN=0→EN=1` + wake 1/2/4/5（§5 修复 1，从未试过）。若恢复 → 只是调度/状态问题。
   - 1b：若 1a 失败，halt core0 后恢复 **完整快照**：CNTXT（0x3000 起，含 r16 bytePC；见 §3.1）`0x1800` 调度表（至少 q161 的 `0x1808` 整字 = `0x01010110`）`0x2a40` UPDATE_FIFO_TABLE（8B 清零或 boot 快照）`0x2a80` flush vector `0x2a28` BBH_TX_QUEUE_ID_TABLE `0x2a60..0x2a7c` 全局寄存器 `0x2a26/0x2a95` 配置字节；然后 `EN=1`、wake 1/2/4/5；随后补 host 侧重发。快照要在 **netdev up 前**、确认 `PROF=0x16000`/`0x1808=0x1010110`/`0x2a28≈0` 时拍（坏 boot 3.44 s 状态与好 boot 相同，可按此判定）。新依据：`UPD0` 坏化（`t1:1499` 后 `0x00000804`）证明只恢复描述符不够，需连 update fifo/全局寄存器一起恢复；`0x2a80` 是 thread1 flush 过滤依据（§2.2）。
2. **Top 2（低风险，立即可做）：boot 早期主动 `EN=0 → 复位/清理上述关键 DS 到 CFE 初始值 → EN=1 → wake 1/2/4/5`**，并加门限：只有 `PROF=0x16000`（THR=5）+ TICK PC 在 0x115 稳定才允许 netdev TX。把坏 boot 检测提前到首包前（不等 5 次 pop 冻结）。风险：需确认 halt 时其它 core/BBH 不依赖 core0（RX 在 core1/2，DS_TM 只管 TX 调度）。
3. **Top 3（2 分钟低风险实验）**：验证唤醒/时钟门控与异常位。
   - 读 `RNR_QUAD q0 GENERAL_CONFIG.POWERSAVE_CONFIG`（quad base+0x570；CFE 开 `enable_q0..q3=1, time_counter=0x20`，`data_path_init.c:907-915`；现场已见清为 0xc8，§3.1），尝试清 enable 位排除 clock-gating 丢唤醒。
   - 读 `CFG_BKPT_CFG/STS`（0x50/0x58）与 `INT_CTRL/INT_MASK/INT_STATUS`（现状 0），排除断点/隐藏异常停核。
4. **Top 4（中期绕过/对照）：M9 TX 临时切到 M8 的 `drv_qm_cpu_tx(QM_QUEUE_CPU_TX_EGRESS=257)` 路径**（不经过 q161/DS_TM）。需在 M9 驱动启用 QM group 4/5（CFE 在 `#ifndef CPU_TX_RING` 下跳过它们，`data_path_init.c:1605-1632`，故板上 g4/g5=0）；M8 probe `xrdp_m3_tx_frame_port()`（`xrdp_m3_probe_main.c:2019-2071`）可抄；注意 CFE eth 驱动 `dev_bcm63xx_eth_impl3.c:878-885` 同款调用。若稳定 → 问题限定在 ring→q161→DS_TM，不涉通用 TX/BBH。
5. **Top 5（长期）：换 new fw0 + new DS 布局（M8 已证 new fw0/gen-src 初始化可工作：p174/p175/p178），或让 M9 在 boot 调 gen-src `data_path_init`，或改 fw0 的 update_fifo/ctx_sleep 自恢复逻辑**；风险高（§5 修复 4）。
6. **保留 §5 的 “首包前自检 + 单帧在途 + warm-up”**：首包前清/核对 `0x1808`、`0x2a28`、`UPD0`、`PDFPTR`；一次只发 1 帧；先 warm-up 确认 pop。

### 7.5 二期新增证据索引

- M8 文档：`docs/plans/M8-stageB-netdev-results.md:18-26, 35-39, 65`；`docs/plans/M8-WRAPUP.md:14, 24, 31`；`docs/plans/M8-harness.md:16, 404`；`docs/plans/M8-xrdp-data-plane.md:48`；`docs/plans/M8-netdev-phy.md:52`。
- M8 probe：`port/xrdp/xrdp_m3_probe_main.c:2019-2071, 2052, 9834`；`port/xrdp/gen-src/objects.mk:1`；`port/xrdp/gen-src/rdp_subsystem/rdp_drv_qm.h:240`；cfg 对象 `port/xrdp/gen-src/rdp_subsystem/runner_fw_0.c`（913 非 NOP，md5 `1180236f…`）。
- CFE TX/唤醒/初始化：`CFE-0034-source/sdkroot/cfe/cfe/board/bcm63xx_ram/src/dev_bcm63xx_eth_impl3.c:833-887`；`CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdp_subsystem/BCM6858/data_path_init.c:1536-1576, 1605-1632, 1755`；`CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_init.c:645-647, 658-678`；`.../rdd/rdd_scheduling.c:137-148, 160-193`；`.../rdp_subsystem/XRDP_AG.h:3399-3406`。
- 日志新证据：`t1:895, 1053, 1061, 1073, 1103, 1241, 1499, 1554, 1678`；`t2:895, 1130, 1131, 1160, 1601`。

## 8. 三期补充：0x1808/0x2a28 语义、thread1 断点精定位、QM/DQM 复位与可执行序列

> 三期只读分析（`/tmp/m9w10-t1_full.log` 坏 boot / `/tmp/m9w10-t2_full.log` 好 boot 原始行 + CFE / gen-src / M9 驱动源码）。**对二期的三处修正**：
> 1. **坏 boot 不是"q161 完全冻结、pop 恒零"**：全局 `NUM_POPPED` 以 ~0.96/s 前进（`NUM_PUSHED` ~3.9/s，约 4:1），但 **q161 的 DQM head 从 14.7 s 到 133.8 s 恒 110484**（tail 110492→111736 持续增长），说明全局 pop 的涓流主要来自其它队列；q161 自身在 **~134.4 s 一次性推进一批**（head 110484→110512、`PDFPTR 0x901→0x800`、`0x1808 0x01010130→0x01010110`、`0x2a28 812→1604`、`PROF 0x2000/0x14000→0x16000`），然后又冻结在 head=110512。判据应改为 **q161 `hd` 停滞 + `PDFPTR` 差 8 + `prefetch_pd=1` + `0x2a28≠0` 同时成立**，不能只看全局 pop。
> 2. **寄存器位域以实测 raw 为准**（与 `XRDP_AG.h` autogen 不符）：`QM_UPDATE_FIFO_PTR (qm+0x6500+g*4)` 实测恒满足 `raw=(hi9<<9)|lo9` 且 `hi9==lo9`（0x20b05=0x105/0x105、0x20100=0x100/0x100、0x804=4/4、0x603=3/3、0xe07=7/7、好 boot `M9-stage3-board-log.md:269` 0x20703=0x103/0x103、0xc06=6/6），按 autogen 的 WR[8:0]/RD[15:9] 解会把 bit17 落进 reserved；`QM_PDFIFO_PTR (qm+0x6000+q*4)` 好 boot 恒两 nibble 相等（t2 实测 0、0x101、0x909、0x808），坏 boot 恒 `hi=lo+8`（0x901、0x109、0x800）。判读用 raw 即可。
> 3. **DSTM 表是 BE 字**（runner 大端），`M9W10 DSTM` 打印的是 `readl` 小端值：`0x2a94` 读 `0x0000a000` ↔ 内存字节 `0x2a95=0xa0`（=160，`FIRST_QUEUE_MAPPING`）；`0x2a28` 读 `0x002c0300` ↔ BE 字 `0x00032c00`。

### 8.1 `0x1808` = q161 的 `prefetch_pd`：fw 私有的 2 槽 PD 预取 ping-pong 位

- 定义：`DS_TM_SCHEDULING_QUEUE_TABLE`（MEM0 `0x1800`，160 项×8B，`rdd_data_structures_auto.h:461-491`）；q161 = entry1 @ `0x1808`。首字节（`0x1808` 处字节 = BE 字 [31:24]）= `rate_limit_enable[7] | block_type[6] | prefetch_pd[5] | enable[4]`；`0x01010130`（raw）→ BE `0x30010101`：prefetch_pd=1、enable=1、bbh_queue_index=1、scheduler_index=1、queue_bit_mask=1；好 boot `0x01010110` 只差 prefetch_pd=0。
- 语义：每队列 2 个 PD 槽的预取 ping-pong 索引。槽表 = `DS_TM_PD_FIFO_TABLE` @MEM0 `0x0000`（320 项×16B，每队列 2 槽）。`prefetch_pd` 指出"下一次取/回填用哪个槽"，每次动作后翻转（写回 bit5，在 host 端 raw 字里 = bit29）。
- **写者只有 fw0 自己**（全仓 grep：CFE / gen-src / M9 驱动 / host 端都没有对 0x1808 的写代码）：
  - thread5 `tx_task`（0x178，w94 起）：w111 `ld.w.alt r14,[r9]`（r9=0x1808）→ w116 由 prefetch_pd 算槽址 → w117 `xoris r14,0x20000000` 翻转 → w118 写回 → w119-120 读 PD → w121-122 清 PD valid → w192 `bb_msg` 给 BBH。
  - thread1 `update_fifo_read` flush 路径（0x548 起）：w401/435/445 同样的翻转（`xoris ...0x20000000`）。
- 现场：**boot 快照 4/4 冷启均为好态**（`M9-stage3-board-log.md:323`：`PROF=0x16000、1808=0x01010110、2a28=0、2a94=0xa000`）；t1 首帧（12.74–14.18 s 的 9 个 skb）之后 15.62 s 首次 dump 即为 `0x01010130`，持续到 132.06 s；135.05 s 变回 `0x01010110` 且不再变。好 boot（m9w13 t4，`M9-stage3-board-log.md:269,328`）`0x1808` 恒 `0x01010110`。
- 布局注意：本文所有 0x1808/0x1010110 判读按 **CFE old** 布局（板上实装）。gen-src 新布局 struct（`port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:690-730`）字段位置不同：`prefetch_pd`=byte0 bit7、`block_type`=byte1 bit7、`enable`=byte1 bit6、`bbh_queue_index`=byte1 bit0..5（`bcm6858_stage3_detect()` 正是靠 `readb(mem0+0x1808)&BIT(4)` 判 old，`bcm6858_xrdp_main.c:2055-2085`）。
- 结论：`prefetch_pd=1` 是"某次取/回填只做了一半"的**奇偶滞留症状**，不是开关；host 回写（§7.4 的 0x1010110 实验）必然无效——QM 内部 PDFIFO 指针与 DQM ring 已错位，重写描述符不会让 QM 出队。

### 8.2 `0x2a28` = `DS_TM_BBH_TX_QUEUE_ID_TABLE[0]`：BBH_TX1 的 TCONT 在途字节计数

- 定义：`DS_TM_BBH_TX_QUEUE_ID_TABLE`，2 项×4B @ `0x2a28`（`rdd_data_structures_auto.h:1135-1156`），每项 `RDD_BBH_TX_QUEUE_ID_ENTRY_DTS` = 24-bit `bytes_in_bbh` + 8-bit `queue`（BE）。
- **硬证据 1（BBH_TX1 直接引用）**：`BTX1+0x10 RNRCFG_1 = 0x00000545`（t1 3.1/16.3/132.8 s 恒值；驱动 `bcm6858_xrdp_main.c:1071-1074` 解码 `TCONTADDR = v & 0xffff`、`SKBADDR = v >> 16`）；`0x545 = 0x2a28 >> 3` → 该字段以 8 字节为单位存表地址，**BBH_TX1 的 TCONT 表就是 0x2a28**。同组 `BTX1+0x18 RNRCFG_2 = 0x000503a9` → `PTRADDR=0x3a9 = (0x1d40+8)>>3`、`TASK=5` → 指向 BBH egress counter 表项 `0x1d48` 并唤醒 **thread5**（与 §8.1 tx_task 吻合）；现场 `0x1d48 = 0x0000000a`（10 个包，与首轮 9 个 skb + 1 吻合）。
- **硬证据 2（值域）**：t1 15.62–132.06 s `readl 0x002c0300`（BE `0x00032c00`）→ bytes_in_bbh=`0x32c`=**812**、queue=0；135.13 s 后 `0x00440600`（BE `0x00064400`）→ **1604**、queue=0（+792 B，对应 134 s 那批 PD 交给 BBH）。entry1（`0x2a2c`）恒 0。
- **写者**：这是 BBH TX 的 TCONT 在途字节计数（硬件/BBH 侧随发送、反压更新）；fw0 无直接绝对地址指令；CFE `rdd_runner_reg_dump.c:494-509` 只 dump；M9 驱动 / gen-src 无写。**不是 host 该预置/清零的配置**——现场写 0x2a28 无效是必然。
- 判读：好 boot 中该值回到 0（`M9-stage3-board-log.md:269,328`；`2a28=0`）；坏 boot 812→1604，说明**首批 812 B 已进入 BBH（BBH_TX1 无事故）**，卡点在 QM-DS_TM 调度侧而不是 BBH。m9w13 的三次坏 boot 该值分别为 0x00260300/0x00780300/0x00fe0300（BE 0x326/0x378/0x3fe = **806/888/1022 B**，`M9-stage3-board-log.md:330`），量级一致。

### 8.3 `update_fifo_read`（thread1）断点：从哪一步开始断

**fw0 流程**（`0x548`=w338，`ctx_sleep` 恢复点 `0x54c` = w339 前）：w338 `r27=[0x2a95]=0xa0(160)` → w339 `r20=[0x2a26]` → w340 `r8=[r11]`（`r11=0x2a40` UPDATE_FIFO_TABLE，8 项）→ w341 若 `r20!=0` 跳 0x658（flush 路径）；正常路径：读 UPDATE_FIFO 表项 → 取 queue → 清表项 → 改 0x1800 描述符 / aging vector → w384-390 `bb_msg cmd=0x03` 再 `cmd=0x01` 给 QM（`BB_ID_QM_RNR_GRID | BBH_QUEUE_TABLE<<16`）→ `ctx_sleep 0x54c,7`。flush 路径（w406-499）：遍历 `0x2a80[0..4]` 5×32-bit bitmap（160 队列），`ffs` 取 q → `ins r12,r13,1,29,20` 用 prefetch_pd 算 PD 槽 → 读 PD，valid 则 w435/445 翻转 prefetch_pd、清 valid、写回 0x1808 → 清 desc/basic sched 位 → w469-499 `call 0x4c`，两次 `bb_msg cmd=0x00`（b13=1）→ 循环。

**现场 mapping（t1 坏 boot）**：

| 时刻 | push/pop | q161 hd/tl | PDFPTR | 0x1808 | 0x2a28 | PROF / PC | 解释 |
|---|---|---|---|---|---|---|---|
| 6.0–12.5 s | 相等 (82115 @12.48) | 110420/110420 | 0x101 | （boot 快照值 0x01010110，§26 四冷启 4/4 PASS） | （快照 0） | 0x16000 / 0x115 | 正常，q161 空闲；t1 最早 DSTM dump 在 15.6 s |
| 14.65–15.62 s | 82135–82138 / 82133 | 110484/110492–110504 | 0x901 | 0x01010130 | 0x002c0300 | PC 0x1b1（16.2 s PROF 0x6000） | 首帧后立即 wedge（hd 停在 110484） |
| 15.39–132.06 s | +393 / +98 | 110484 / 111736 | 0x901 恒 | 0x01010130 恒 | 0x002c0300 恒 | 0x6000 / 逐 tick 扫 0x1b1..0x1fed | q161 出队冻结；PDFPTR 恒差 8 |
| 133–135 s | 82550/82242 | 110512/111756 | 0x800 | 0x01010110 | 0x00440600 | 0x2000→0x14000→0x16000 | 一次性推进一批（thread5 实际运行） |
| 135–141 s | 82590/82254 | 110512/111872 | 0x800 恒 | 0x01010110 | 0x00440600 | 0x16000 | 再次冻结；141.9 s 试 `btxrst 0x7fff`（txrstcmd 0→7fff）后仍未恢复 |

- `0x2a26=0`（`2a24` 字 = 0）、`0x2a40=0`、`UPD0=0x20b05`（g0 的 `UPDATE_FIFO_PTR`，WR==RD）→ **update fifo 环已排空**，thread1 不在 flush 路径，也不是"表项取不走"。
- `QM g0` 配置正确：`RNRC=0x00010100`（bb=0, task=1=thread1, en=1）、`QCFG=0x00ff00a0`（160..255）、`PD=0`（`pd_fifo_size` 编码 0 = **2 槽**）、`UPD=0x2a40`（`upd_fifo_size` 编码 0 = **8 项**；`rdp_drv_qm.h:149-163`）。dump 里 `size=0` 是编码 0，不是 0 项。
- 坏 boot `PROF=0x6000` → `THR=1`、`IDLE=1`(bit13)、`ACTIVE=0`；PC 逐 tick +351 word 扫过含 NOP 区（代码止于 w499=0x1f3，而 PC 到 0x1fed）；wedge 前一刻 PC=0x115（好 boot 静止 PC 常见值，但也可为 0x13c/0x139f/0x14d9，`M9-stage3-board-log.md:307,324`，故不能拿 PC==0x115 当唯一判据）。
- 134.4 s 批量推进时 `PROF=0x2000`（THR=0,IDLE=1）→ `0x14000`（THR=5,IDLE=0）→ `0x16000`（THR=5,IDLE=1），同时 hd/tl、PDFPTR、0x1808、0x2a28、UPD0（0x20b05→0x804）同步前进 → **thread5 能跑、能发一批**。
- 结论（修正 §7.3 第 6 条）：断点精确地落在 **"QM 对 q161 的 TM/PDFIFO 指针与 core0 thread1 的唤醒-返回"**：QM 侧 `PDFIFO` 停在 `hi=lo+8`（16 槽环里 8 个未配对项；若低 nibble 为 RD 也是同样 8 的错位）、`prefetch_pd=1`、`hd` 不动；而 core0 没死（134 s 证明能跑一批）。两种候选机制：(A) QM→runner 的 g0 唤醒（`bb=0, task=1`）在某次事件后丢失/被门控，runner 只靠残余事件偶尔跑一批；(B) thread1 被唤醒后没能回到 `ctx_sleep`（PC 逃逸到代码区外 NOP 区、THR 恒 1）。两者都是"QM g0 唤醒 ↔ core0 thread1 状态"的耦合，不是 QM 数据面整体坏死、不是 host 填 ring 问题、不是 BBH 事故。

### 8.4 QM/DQM 复位原语与可执行序列

**可用寄存器**
- `QM_ENABLE_CTRL` qm+0x00（CFE `rdp_block_enable` 写 `0x307`：FPM_PREFETCH[0]|REORDER_CREDIT[1]|DQM_POP[2]|RMT_FIXED_ARB[8]|DQM_PUSH_FIXED_ARB[9]；现场 0x307）。
- `QM_SW_RST_CTRL` qm+0x04（self-clearing；`XRDP_AG.h:73-130`）：bit0..3 FPM_PREFETCH0..3、bit4 NORMAL_RMT、bit5 NON_DELAYED_RMT、bit6 PRE_CM_FIFO、bit7 CM_RD_PD_FIFO、bit8 CM_WR_PD_FIFO、bit9 BB0_OUTPUT_FIFO、bit10 BB1_OUTPUT_FIFO、bit11 BB1_INPUT_FIFO、**bit12 TM_FIFO_PTR_SW_RST (0x1000)**、bit13 NON_DELAYED_OUT_FIFO。`ag_drv_qm_reset_ctrl_set`（`xrdp_drv_qm_ag.c:1230-1279`）在 CFE / gen-src **无调用者**，板上从未试过。
- `QM_EGRESS_FLUSH_QUEUE` qm+0x11c（QUEUE_NUM[8:0]、FLUSH_EN bit9；q161 → `0x200|161 = 0x2a1`），无调用者、未试。
- `QM_RUNNER_GRP` qm+0x300+g*0x10（RNRC/QCFG/PDFIFO/UPD；g0 值见上）。
- DQM（`xrdp+0x18004c`）：`CFGB = 0x1fbc+q*32`（bit31 ENABLE；q161 → `0x33dc`）、`CFGA = 0x1fb4+q*32`（q161 → `0x33d4`；Q_SIZE[31:16]/START[15:0]，实测 `0x00603c60`；`dw` 的基址是 `xrdp+0x18004c`）、`DQMS = 0x7b4+q*4`、`HEAD_PTR = 0xfb4+q*8`（q161 → `0x14bc`）、`TAIL_PTR = 0xfb8+q*8`（`0x14c0`，只读口径）、`NUM_PUSHED/QM+0x1c`、`NUM_POPPED=0x20`。DQM 无独立 SW reset 寄存器。
- BBH_TX1 `tx+0xb0 TXRSTCMD`：bit0 CNTXTRST、bit1 PDFIFORST、bit2 DMAPTRRST、bit3 SDMAPTRST、bit4 BPMFIFORST、bit5 SBPMFIFORST、bit6 OKFIFORST、bit7 DDRFIFORST、bit8 SRAMFIFORST、bit9 SKBPTRRST、bit10 STSFIFORST、bit11 REQFIFORST、bit12 MSGFIFORST、bit13 GNXTFIFORST、bit14 FBNFIFORST（现场 `txrstcmd=0`；`btxrst 0x7fff` 已试无效）。
- 全芯片：`xrdp_power_reset()`（`xrdp_m3_probe_main.c:1760-1831`）+ `bcm_ubus_config()` + `data_path_init()` 全链（M8 通道，已证可用）。

**可执行序列（由轻到重；全部现有 debugfs 可做；每步后 2 s 读 3 次判据）**
判据：`PDFPTR (qw 0x6000)` 的 `hi==lo`、`dw 0x14bc/0x14c0` 的 hd 前进、`mw 0 0x1808` 应 `0x01010110`、`mw 0 0x2a28`、`dw 0x1c/0x20` push-pop 差缩小；再用 ping/ARP 单帧验证。

- **S1（最对症、最小侵入，先做）：复位 TM FIFO 指针 + 重启 g0 轮询 + 重启 q161 DQMOL**
  1. `qw 0x04 0x1000`（TM_FIFO_PTR_SW_RST；读回确认自清）
  2. 重写 g0：`qw 0x300 0x00010100`；`qw 0x304 0x00ff00a0`；`qw 0x308 0x00000000`；`qw 0x30c 0x00002a40`
  3. `dw 0x33dc <v&~0x80000000>` → 读回 → `dw 0x33dc <v|0x80000000>`（只关/开 q161 的 DQM CFGB bit31）
  4. 若仍无效：`qw 0x11c 0x000002a1`（q161 egress flush；读回自清）后重复 2/3。
  风险：TM_FIFO_PTR 复位清 160..255 组的大在途 PDFIFO/update 指针（正在排队的 160..255 包会丢；测试机可接受）；DQM CFGB 只影响 q161。**注意**：只做 S1 若 thread1 上下文仍逃逸，QM 指针归位也可能再被唤醒卡回去 → 无效则做 S2。
- **S2（S1 + core0 软重启 + 显式 wake 1/5；= §7.4 Top1a 与 S1 的新组合）**：`rw 0 0x00 <v&~1>` → 100 µs → `rw 0 0x00 <v|1>` → `wake 0 1` → `wake 0 5`。要点：**先 S1 归位 QM 指针再唤醒**（旧顺序是带坏指针唤醒，可能又卡回旧态）。m9w13 的 Top1a（只 EN 0→1 + wake，`M9-stage3-board-log.md:331`）已证无效（PROF 恒 0x6000/0xa000、PDFPTR 仍 0x109、ping FAIL），但它从未在 S1 归位之后测过。
- **S3（开机预防，建议与 S1/S2 并行做）**：首包前自检，条件 `PROF==0x16000（IDLE=1,THR=5,ACTIVE=0） && 连续 2 个 tick 的 PC 不变 && q161 PDFPTR hi==lo && 0x1808==0x01010110 && hd==tl && 0x2a28 近 0`（**不要用 PC==0x115**，好 boot 静止 PC 可为 0x13c/0x139f/0x14d9 等，`M9-stage3-board-log.md:307,324`）；不满足则 `EN=0` → 写 `mw 0 0x1808 0x01010110`、清 `mw 0 0x2a40/0x2a80/0x2a28` → `qw 0x04 0x1000` → 重写 g0 → `EN=1` + wake 1/5 → 复检，仍不满足才 fail。把坏 boot 挡在首包之前（现场坏 boot 首帧即 wedge）。
- **S4（判定性对照）**：若 S1/S2 后 `PDFPTR` 已平衡但 `hd` 仍不动，先单独做 `qw 0x11c 0x2a1` 区分"QM 出队引擎坏"还是"runner 未回执"；都无效则做全域软复位：`qw 0x00 0x303`（去 DQM_POP）→ `qw 0x04 0x1000`（必要时加 0x10/0x20 等，**不要随手加 bit9..11**，会影响 RX/其它端口）→ 重写 g0/g3/g8 与 q256/267/268/269 的 QM 配置及 qcontext（`qm+0x800+q*4`：q161=0、q256=0xe0d、q257=0xe00、q267=0xe1d）→ `qw 0x00 0x307`。
- **S5（最重但最彻底）**：`xrdp_power_reset()` → `bcm_ubus_config()` → `data_path_init()`（M8 路径）→ `bcm6858_stage3_*` 重新配置。
- **不要做**：host 改写 `0x1808`/`0x2a28`/`0x2a80`（已证无效，还可能叠加第二错态；`M9-stage3-board-log.md:333`）；仅 `qw 0x00` re-enable（指针未归位）；只 `btxrst`（m9w10 141.9 s `txrstcmd=0x7fff` 及 §25 `btxrst` 后 `PDFPTR 0x109→0x008` 仍停摆，`M9-stage3-board-log.md:268` → 反证卡点在 QM-DS_TM 侧）。

### 8.5 M9 驱动 vs CFE：QM/数据面配置差异（为什么 M9 这么脆）

| 项 | CFE（stock） | M9 驱动 | 现场 / 影响 |
|---|---|---|---|
| 初始化范围 | `data_path_init()` 全链（runner_init→rdd_data_structures_init→…→rdp_block_enable） | 仅 `stage2/stage3` 手写若干，不调 `bcm_ubus_config()`（`bcm6858_xrdp_main.c:1167-1175` 注释） | M9 依赖 CFE 遗留态；RX 正常靠遗留 |
| QM g0（q160..255） | `bb=0 task=1`、QCFG 160..255、PD base0/size2、UPD 0x2a40/size8、en=1（`data_path_init.c:1536-1576`） | 未动 | 现场一致 `RNRC=00010100 QCFG=00ff00a0 PD=0 UPD=2a40` |
| QM g4/g5（q257/258） | **`#ifndef CPU_TX_RING` 跳过（未配）**（`data_path_init.c:1605-1632`） | `bcm6858_stage3_qm` 手写（g4 QCFG=0x01010101/RNRC=0x00010002；g5 QCFG=0x01020102/RNRC=0x00010102；old 布局 PD/UPD=0x1640/0x15c0、0x1680/0x1600；new=0x2480/0x23c0、0x24c0/0x2400）——但 `stage3_tbl=0`（默认）整段跳过（`bcm6858_xrdp_main.c:4528-4535`） | **现场 g4/g5 全 0** ⇒ 写入未落地；Top4 的 q257 旁路当前未启用 |
| QM g3 / g8 | q256 bb1/task2；q267..268 bb1/task14 | 未动 | 现场 `g3 RNRC=00010201 QCFG=01000100 PD=0xc00 UPD=0xb80`、`g8 RNRC=00010e01 QCFG=010c010b PD=0xa00 UPD=0xbc0` |
| QM_ENABLE_CTRL | 0x307 | 未动 | 现场 0x307（DQM_POP 在） |
| QM_SW_RST / EGRESS_FLUSH | 从不调用 | 从不调用 | S1/S4 属全新 |
| DQM CFGA/CFGB/head/tail | CFE `qm_init` 初始化 | `stage2_s2_6b` 仅对 q161 等写 CFGA/CFGB（`dw 0x1fbc+q*32 \|= bit31`） | 现场 q161 `CFGA=0x00603c60 CFGB=0x80000000`；无 host 复位路径 |
| BBH_TX1（RNRCFG_1/2、TCONT、clkgate） | CFE `bbh_tx_init`（`RNRCFG_1=0x545`、`RNRCFG_2=0x503a9`、clkgate `0f200f01`） | 未改 | 与 pre 值一致 |
| SDMA / UBUS | CFE `bcm_ubus_config()` 等 | M9 不调 | M8 曾因缺失挂 RX |
| runner 固件/布局 | CFE old（fw0 444 非 NOP；DS old 布局） | 期望 old（`stage3_tbl=0`） | 一致 |
| core0 上下文/DS 初始值 | `rdd_init.c:177-370` 预置（CFE 只配 image0） | 无 | wedge 时与 boot 快照的逐字 diff 未做（现有 `c0snap` 可做） |

### 8.6 修复建议（三期排序）

1. **S1（新，最对症、风险最低）**：wedge 时 `qw 0x04 0x1000` + 重写 g0 四寄存器 + `dw 0x33dc` 位31 关→开（可选 `qw 0x11c 0x2a1`）。判据：`PDFPTR 0x901→hi==lo`、`hd` 前进、`0x1808→0x01010110`。依据：§8.1/8.3 证明错位在 QM 的 TM/PDFIFO 指针与 q161 队头，而 core0 仍能跑 batch。
2. **S2（S1 + core0 `EN=0→EN=1` + wake 1/5）**：先归位 QM 指针再把 thread1 从逃逸 PC 拉回 `ctx_sleep`。§7.4 的 1a 未在"QM 指针已归位"前提下测过，属新的判定性实验。
3. **S3（开机预防自检）**：首包前用 `PROF/PC/PDFPTR/0x1808/hd==tl` 判活，坏则 EN=0 下做干净初始化（0x1808/0x2a40/0x2a80/0x2a28 → TM 指针复位 → g0 → EN=1+wake）后再放行 TX。
4. **S4/S5 兜底**：判 q161 egress flush 对照；仍无效再全域 QM 软复位（不含 bit9..11）或 `xrdp_power_reset`+全链重初始化（M8 路径）。
5. **不要做**：host 写 0x1808/0x2a28/0x2a80、仅 re-enable QM、只 btxrst（均已有无效证据）。

### 8.7 三期新增证据索引

- 日志：`/tmp/m9w10-t1_full.log:866-871`（BTX1 pre：0x545/0x503a9/clkgate）、`:1058-1072`（wedge 15.5 s DSTM/STAT/QM GLOB）、`:1499-1502`（33.8 s STAT/CNT）、`:3095-3109`（134.4–135.2 s 批量推进前后）、`:3224-3233`（141 s 复测）；`/tmp/m9w10-t2_full.log`（好 boot 全程 `PDFPTR` hi==lo、`hd==tl`）。
- 驱动：`work/m9-build/.../bcm6858_xrdp_main.c:1820`（QM 组偏移）、`:2855-2887`（M9Z5 组/队 dump）、`:2903-2924`（g0..g15 解码）、`:3077-3098`（STAT）、`:3603-3760`（debugfs 写命令）、`:1066-1076`（RNRCFG_1/2 解码）。
- CFE：`.../BCM6858/autogen/XRDP_AG.h:73-130`（QM_SW_RST_CTRL 位）、`:14829-14856`（QM 全局偏移）、`:14917`（EGRESS_FLUSH_QUEUE 0x11c）、`:15623-15643`（DQM 偏移）、`:12858-12859`（BBH_TX RNRCFG_1 TCONTADDR）；`.../gen-src/rdp_subsystem/xrdp_drv_qm_ag.c` 同源 `CFE-0034-source/sdkroot/rdp/drivers/rdp_subsystem/BCM6858/autogen/qm/xrdp_drv_qm_ag.c:250-319`（rnr_group_cfg_set/get）、`:2815-2856`（pdfifo/update_fifo_ptr_get）、`:1230-1279`（reset_ctrl_set，无 caller）；`.../xrdp/rdp_drv_qm.h:149-163`（fifo size 编码）；`.../BCM6858/data_path_init.c:1536-1576, 1605-1632`；`.../rdd/rdd_data_structures_auto.h:461-491, 1135-1156`；`.../rdd/rdd_runner_reg_dump.c:494-509`。
- fw0：`CFE.../firmware_bin/runner_fw_0.c` w111-122（tx_task prefetch_pd 翻转）、w338-390（update_fifo_read 正常路径）、w401-499（flush 路径）；反汇编 `/tmp/fw0.dis`。

## 附录：关键文件与行号索引

- 工具：`vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr-asm.py`（`disasm` CLI `:1444-1521`）；6856 约定注释 `runner/rnr_host_bridge.S:9-23`（**非 6858**）。
- CFE 固件：`CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/firmware_bin/runner_fw_0.c`；加载 `CFE-0034-source/sdkroot/rdp/drivers/rdp_subsystem/xrdp/rdp_drv_rnr.c:138-180, 238-253`。
- CFE 初始化：`CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_init.c:177-190 (global regs), 192-370 (context)`；`.../rdd/rdd_runner_0_labels.h:6-18`；`.../rdd/rdd_runner_defs_auto.h:42,52,72,117,135,156`；`.../rdd/rdd_scheduling.c:180-190, 221-260`；`.../rdd/rdd_runner_reg_dump_addrs.c:130-270, 1040-1200`；`.../rdp_subsystem/BCM6858/data_path_init.c:854-855, 907-915, 1755`；`.../rdp_subsystem/BCM6858/rdp_platform.c:106`。
- 数据结构：`CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_data_structures_auto.h:461-491 (sched queue desc), 1135-1156 (BBH_TX_QUEUE_ID_ENTRY)`。
- 寄存器定义：`port/xrdp/gen-src/rdp_subsystem/XRDP_AG.h:3734-3750 (PC_STS), 3754-3781 (PROFILING_STS), 15722-15792 (RNR_REGS)`；`XRDP_RNR_REGS_AG.c:34-49 (GLOBAL_CTRL), 1404-1416 (PC_STS 描述)`。
- M9 驱动：`work/m9-build/owrt-crysister/build_dir/target-aarch64_cortex-a53_musl/linux-bcmbca_generic/linux-6.18.64/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_xrdp_main.c` — RNR offset 定义 `:140-210`；`ds_old/new` `:1852-1875`；`RXPROBE` 打印 `:2639`；`M9Z5` `:2862-2935`；TICK `:2993-3015`；`M9W10 STAT` `:3051-3068`；DSTM dump `:3105-3128`；debugfs 写命令 `:3155-3228`；`Stage2 halt/probe` `:4334-4520`；S2-4 wake `:4560-4640`；debugfs 创建 `:4815`。
- 文档：`docs/plans/M9-stage3b-rx-results.md:43-55`；`docs/plans/M9-stage3-board-log.md:195-280`；`docs/plans/M9-stage2-board-log.md:195-225`。
- 日志：`/tmp/m9w10-t1_full.log:1053,1061,1066,1067,1071,1150,1241,1499,2989,3080,3085,3168,3357`；`/tmp/m9w10-t2_full.log:786,895,968,1069,1160,1502`；`/tmp/m9w10-t3_full.log:1079`；`port/owrt-test/logs/board-m9j.log:804-807,825-828`。
- 三期（§8）：`/tmp/m9w10-t1_full.log:866-871,1058-1072,1499-1502,3095-3109,3224-3233`；`/tmp/m9w10-t2_full.log`（好 boot）。

## 9. 四期：多口（lport1/2/3）下 q162 偶发 TX 停摆——与 Type B 对照（m9w28c t2/t3 日志分析）

> 触发：`m9w29` 在 LAN3 外壳（驱动 lport2/eth1/PHY3，`first_q=162`、`tx_inst=2`、`flow=291`，`bcm6858_xrdp_main.c:662-685`）验 `m9w28c` 镜像，6 次冷启 4 好（t1/t4/t5/t6）+ **t2/t3 两次坏 boot**：TX 描述符 consumed=1 但 q162 DQM 卡滞（积压 ~33 tokens），q161 / keepalive / BBH_TX1 正常，core0 idle。日志 `/home/enthlinn/BGW320/port/owrt-test/logs/board-m9w28c-t{1..6}.log`（t1 缺失；文件头是上次运行尾部，须从最后一个 `Booting Linux on physical CPU` 之后解析）。
> 本节只读日志分析，未上板；`m9-fw0-recon` 的固件/初始化事实引用见 `docs/plans/m9-fw0-recon.md` 与本文 §8。

### 9.1 关键状态：t2/t3（坏）vs t4/t5/t6（好）

| 量 | t2 坏 | t3 坏 | t4 好 | t5 好 | t6 好 |
|---|---|---|---|---|---|
| boot 3.1s `m9w27 TBL` q162 | HEAD=TAIL=110320, PDFPTR=0, CFGB=0x80000000 | 同 | 同 | 同 | 同 |
| boot 3.1s QM g0 | RNRC=0x00010100 QCFG=0x00ff00a0 PD=0 UPD=0x2a40 | 同 | 同 | 同 | 同 |
| DQM **全局** NUM_PUSHED − POPPED（75s；`dqm+0x1c/0x20`，含 q161 KA 等所有队列） | 82500−82466 = **34** | 82486−82455 = **31** | 82517−82517 = 0 | 0 | 0 |
| DQM q162 HEAD/TAIL（75s） | 110372 / 110504 | 110376 / 110500 | 110540 / 110540 | 110540 / 110540 | 110540 / 110540 |
| **QM q162 PDFIFO_PTR**（75s） | **0x00000901**（WR=1 RD=9） | **0x00000008**（WR=8 RD=0） | 0x00000909（WR=RD=9） | 0x00000909 | 0x00000909 |
| QM q162 PDFIFO_PTR（mp_tx 前） | 0x00000901 | 0x00000008 | 0x00000808 | 0x00000808 | 0x00000808 |
| QM q161 PDFIFO_PTR（75s） | 0x00000909 | 0x00000909 | 0x00000000 | 0x00000101 | 0x00000101 |
| QM q163 PDFIFO_PTR | 0 | 0 | 0 | 0 | 0 |
| q161 DQM hd/tl（75s） | 1144 / 1144 | 1096 / 1096 | 1164 / 1164 | 1152 / 1152 | 1136 / 1136 |
| q163 DQM hd/tl | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 |
| core0 RNR | PC=0x115 EN=1 | PC=0x115 EN=1（boot ARP burst 13.60s 0x274、15.76s 0x387 瞬时） | PC=0x115 | PC=0x115 | PC=0x115 |
| core2 RNR | PC=0x1b7 EN=1 WK=0x3 | 同 | 同 | 同 | 同 |
| DQM `tok` | 292 恒定 | 292 恒定 | 292 | 292 | 292 |
| `BTx1 DBG SRAMPD` | 7→10→9→8 | 同量级 | 同 | 同 | 同 |
| mp_tx 单帧后 q162 PDFPTR | 不变 | 不变 | 0x808→**0x909** | 0x808→0x909 | 0x808→0x909 |

- **boot 态 M9MP dump（~4.3s）在 t2/t3/t4/t5/t6 五份日志里全部存在且完全一致**：`schedq[0..6]` = q160..166 对应 `prefetch=0`、`en=1`、qbm=0x01、quantum=1；q161/q162/q163 分别 `w0=0x01010110/0x01020210/0x01030310`、`w1=0x00000100`、`bbhq=1/2/3`、`sched_idx=1/2/3`；`basicsched[0..3]` = `0x00ff4231 / 0x00ff1231 / 0x00ff2231 / 0x00ff3231`（w2=4/1/2/3）；`bbh_tx_queue_id[0..1]=0/0`、`first_queue_mapping(0x2a95)=0xa0`、`flush_cfg(0x2a26..27)=0`、`action_ptr(0x2a00..)=0x50034c04 0x50035003`（按 16-bit BE 半字解码 = `[0]=0x44c`(basic_scheduler_update_dwrr)、`[1..15]=0x350`(scheduling_action_not_valid)、`[16]=0x2c8`(scheduling_update_status)，与 fw0 一致）；`update_fifo_table(0x2a40..0x2a5c)` 全 0；`BBH_TX1/2/3` 三个实例 `BBCFG=0 DDRCFG=0x20200001 SBPMCFG=0x00000c02 PDBASE=0x00090000 PDSIZE=0x00080008` **完全相同**；`flow289/291/293` vport=1/2/3；`q162` DQM `HEAD=TAIL=0x1aef0`、`SZ=0x00400003`、`CFGA=0x00603cc0`、`CFGB=0x80000000`；`q161` HEAD=TAIL=0、`CFGA=0x00603c60`。→ **静态/启动态在好/坏 boot 间无差异**（与 Type B 同结论），差异只在运行时态。
- `0x1808`/`0x2a28`：`m9z5` 周期只在 `q161` 行给出 `PDFPTR`/`UPD0`，不打印 `0x1808`；`0x1808` 仅 `Stage3 DS core0 schedq1: 10 01 01 01 00 01 00 00`（=LE 0x01010110，五份日志相同）与 `M9MP[boot]` dump 打印；`0x2a28` 仅 `M9MP[boot]`（=0）打印；**m9w28c 日志缺运行期（>30s）的 `0x1808`/`0x2a28` 采样**，无法判断坏 boot 在 34.8s 刹停时 `prefetch_pd` 是否已翻转为 1（Type B 特征）。BBH_TX 计数：`m9z4` 只读 `BBH_TX1`（`bcm6858_stage3_tick`/`bcm6858_btx_dump` 固定 `bcm6858_bbh_tx_inst(priv, BCM6858_STAGE3_LAN_PORT=1)`），**q162 走 BBH_TX2（`bbh_tx_inst=2`），从未被采样**。`m9w27` 的 `schedq w0=0` 是只读打印 bug（`bcm6858_stage3_tbl_check :2258-2281` 读 `m0+0x1800+q*8`，q=161..163 越过 160 项，读到 0）。
- `m9y TX[skb]` 与 `ser`（`bcm6858_hw_tx_port` `:4511-4570`）：`ser` 是**本次调用**内两个"等全局 DQM 排空（push==pop）/等全局 pop 追上（`NUM_POPPED >= p0+1`）"等待的 20ms 超时次数（0/1/2）；**首个 `ser=1` 的帧即卡滞起点**（该帧提交后 DQM pop 未在 20ms 内追上；一旦全局 lag≥1，此后每次发送两个等待都超时→`ser=2`）。t2：`ser=1` 首现于 **34.80 s**（len=60 ARP）；此前 13 帧全部 `ser=0`（13.25–15.42s boot burst 10 帧 len 130..342、30.31s len=174、32.71s 与 33.74s len=60）——恰好等于 q162 HEAD 110372（=110320+13×4）。t3：`ser=1` 首现于 **37.76 s**；此前 32.70/33.74/34.78/36.71 的 4 帧 len=60 均 `ser=0`，q162 HEAD 75.16s =110376（14 帧）。之后 t2/t3 每秒 1 帧 len=60 全部 `ser=2`。
- 主机侧抓包（`/tmp/hostping-m9w29-t{1,2}*.out`、`/tmp/m9w29_run.out`）在坏 boot 中**只见宿主自己发出的 ARP request（who-has 192.168.1.77）与 ICMP echo request，从未见板侧 ARP request/ICMP reply**；而 q162 HEAD 在卡死前已前进 13/14 帧。→ **"DQM pop 前进 ≠ 帧已上线"**（DQM 弹栈可能早于/独立于 BBH_TX2 真正发包），因此"首个未上线帧"早于 34.80s 的首个 `ser=1` 帧（32.71/33.74 的 ARP req 可能已 pop 但未发出）；上板需用 BBH_TX2 发送计数或线侧抓包区分"QM 出队即卡"与"出队后 BBH_TX2 不发"。
- `m9w27 mp_tx`（`:4085-4180`，lport2 发单帧 `bcm6858_hw_tx_port(...,lport=2)`，`tx_inst=2 first_q=162`）：
  - t4 好：`push 82516→82517(+1) pop 82516→82517(+1) HEAD 110536→110540 TAIL 110536→110540 PDFPTR q162 0x808→0x909`（t5/t6 同，start HEAD=TAIL=110536）。
  - t2 坏：`push 82499→82500(+1) pop 82466→82466(+0) HEAD 110372→110372 TAIL 110504→110508 PDFPTR q162 0x901→0x901`（`consumed_ok=1`——描述符被消费但 DQM 没 pop，帧进队后卡住）。
  - t3 坏：`push 82486→82487(+1) pop 82455→82455(+0) HEAD 110376→110376 TAIL 110500→110504 PDFPTR q162 0x008→0x008`。
  → 坏 boot 单帧 mp_tx 能写入 QM（TAIL +4）但 DQM 不 pop，**PDFIFO_PTR 不变**——与"QM 侧写侧也拒绝/握手卡住"一致（若只是 DQM 弹栈问题，应当看到 PDFIFO 指针推进而 DQM 不动）。
- `m9w27 mp_tx BBH_TX2 delta`（`:4067-4079` 读 tx+0x700..0x73c）：所有 boot 都打印**无意义的大负数**（t4 SRAMPD=-27375、SRAMBYTE=-1259620；t2=-27375/-1259620；t3=-27376/-1259682），说明 tx_inst=2 上 0x700..0x73c 计数偏移不可用（或这些是 gauge/被清零而非累计计数），该行**不能用来判定 BBH_TX2 是否有 drop**；需要从 `XRDP_AG.h` 的 BBH_TX 计数寄存器表核对正确偏移后再采样。`m9z4` 的 `BTx1 DBG`（`bcm6858_btx_dump :2975` 起，读的是 `BCM6858_STAGE3_LAN_PORT=1` 即 BBH_TX1 的 gauge：SRAMPD/SRAMPKT/SRAMBYTE 如 10/10/600=10×60B）与 q162 无关。

### 9.2 Type B 判据：部分成立，机制签名一致

- **成立的部分**：① QM q162 内 PD 积压（DQM 全局 push−pop 差 31/34、q162 HEAD 冻结而 TAIL 续增，PDFPTR WR≠RD 且 Δ=8 mod 16 与 Type B q161 的 0x901/0x109 完全同型）；② core0 全程 idle（PC=0x115、EN=1），**没有** Type B 的 PC 逃逸扫描（0x1b1..0x1fed，PROF CURR_THREAD=1）——t2/t3 的 `m9z4` 只打印 PC/EN/WK，未打印 PROF；③ RX（core1）/core2（core2 在 RNR 里 PC=0x1b7 但那是 CPU_TX 引擎，q161/KA 仍通）正常。
- **不成立/差异的部分**：① **q161 完全正常**（hd==tl、KA 逐帧 pop、PDFPTR 0/0x101 健康），而 LAN1 Type B 是 q161 卡；② 坏 boot **无 core0 唤醒痕迹**（无 PC 0x548 附近、无 THR=1 活跃），更像"QM q162 侧从未把事件交给 runner / runner 没有消费 q162 的 update 请求"，而非"runner 线程跑飞"；③ t2/t3 **第一次失败出现在首个 ARP req（32.71s, len=60）起，主机 ARP 应答（RXVP plen=60）从未出现**（好 boot 32.782s 收到 ARP reply 并随即发 98B ICMP reply）；`ser` 判据给出 DQM 弹栈卡死起点 = 首个 `ser=1` 帧 **t2 34.80s / t3 37.76s**（此前 q162 已 pop 13/14 帧），但主机抓包在整个坏 boot 中未见板侧任何 ARP request → **更早的 ARP 首帧已"DQM 已 pop 而未上线"**（DQM 弹栈不等于 BBH_TX2 发出，见 9.1 第 5/6 条）；需上板确认第一个未上线帧是 ARP req 还是其后某帧，以及卡点在 QM 出队还是 BBH_TX2 发送。
- 结论：**不是同一触发点（q162 特有条件），但是同一类 QM↔PD-FIFO 相位/握手卡滞签名**（PDFIFO WR/RD 仅 bit3 差 8，且该签名在历史 M8 UBUS 窗口 hang 的 q268 上也出现过，见 9.3）。

### 9.3 PDFIFO_PTR 的实际含义（重要修正）

- 字段定义 `XRDP_AG.h:1258-1276`：`WR_PTR[3:0]`（bit0..3）、`RD_PTR[3:0]`（bit8..11），其余保留；`XRDP_QM_GPL_AG.c:1184-1200` 描述仅 "PDFIFO per queue rd/wr pointers"，无单位说明；getter `xrdp_drv_qm_ag.c:2824-2828`。
- **实测统计（t2–t6 全部 q161 TICK）**：健康态 `WR == RD`，半字节只取 `{0,1,8,9}`（bit0、bit3 可变，bits1-2 恒 0）：0x000×42、0x101×44、0x808×40、0x909×58；q256/q268/q257 同型。t4 q161 连续 14 tick（每 tick hd 前进 0–11×4 帧）验证：**bit0 = 帧数奇偶**（偶 delta 不变、奇 delta 翻转，13/13 吻合）；**bit3 是第二个 1-bit 状态位**，与帧数无简单线性关系（可能为"相位/槽有效"或 prefetch 相位）。因此 PDFIFO_PTR **不是** PD 计数/指针值，而是每队列 **PD-FIFO 写侧/读侧的 2-bit 握手相位**（bit0 槽位/奇偶 + bit3 相位）。
- 卡死态 = **WR 与 RD 的 bit3 相位不一致（Δ=8）**，bit0 仍一致（t2 0x901：WR=1、RD=9；t3 0x008：WR=8、RD=0）。历史同型：M8 UBUS 窗口 hang `q268 pdfifo=0x00000109 wr=9 rd=1`、`0x00000901`，DQM popped 冻结在 8、queued=197（`/home/enthlinn/BGW320/port/owrt-test/logs/board-p122.log`；根因 skip_ubus_reconfig=1 致 runner 访问到未重映射的 UBUS 窗口，p140 修复）；`board-m9w10-t1/t2` Type B q161 也为 0x901/0x109。**同一个 Δ=8 签名跨越三种故障**（UBUS 窗口错、Type B q161、多口 q162）→ 强烈提示它反映的是 **QM 的 PD-FIFO 写侧与 runner 侧读/确认侧失步**（QM 写入了而 runner/BBH 未取走并回送 ack），而不是"8 个 PD 在排队"。
- 旧 M3 探针注释 `(4 ptr units per 16B slot, not raw PD count)`（`port/xrdp/m3-build-p130/xrdp_m3_probe_main.c:5529` 的 `ptr_delta_words`/`pd_slots_hint`）与 bit0=帧奇偶矛盾，属未验证旧猜，不应再用来解读 PDFIFO。
- `QM_UPDATE_FIFO_PTR`：`WR[8:0]`、`RD[15:9]`（`XRDP_AG.h:1278-1290`）。全部日志 WR mod 128 == RD（0x20d06→WR=262 RD=6；0x105→WR=0x105=261? 实际 0x105=261，RD=0? —— 需按 9-bit/7-bit 位宽核对），未见失配；update fifo 环健康。

### 9.4 机理假设（q162 特有 vs 共性）

- **H1（首要）：QM 侧 q162 队列组/表/BBH 映射错误或未对齐，导致首帧 PD 发出后 QM 写侧与 runner/BBH 读侧相位永久失步（PDFIFO Δ=8、DQM 不再 pop）。** q162 属 g0（q160..255，RNR task=1/update_fifo 线程 1，BBH=0）；q161 也属 g0，但 q162 的 `bbh_queue_index=2`、`scheduler_index=2`、`flow=291`、`tx_inst=2`（BBH_TX2）。可能点：① `schedq[2]`（0x1810）的 `prefetch_pd` 初值与 q162 的 PD FIFO 槽（`0x1440`/`0x1450`，2 槽 = `0x40` 字节/队列…… 实际 PD_FIFO 表 320 项 × 16B，每队列 32B：`0x0000 + q*32`，槽 0 = +0、槽 1 = +16；q162 槽基 = `162*32 = 0x1440`）不一致，导致 runner 写槽 1 而 QM 期望槽 0（或相反）→ 一个帧后相位错位；② `DSTM/BBH_TX2` 的 `RNRCFG_1/2`、`PDBASE/PDSIZE`（BBH_TX1 为 0x90000/0x80008，BBH_TX2 未采样）配置差异；③ `BBH_TX2` 的 `TXRSTCMD.PDFIFORST` 或 `QM_SW_RST_CTRL.TM_FIFO_PTR_SW_RST` 在 CFE 启动或首次使用前未复位/复位时序不对。**与 Type B q161 的共性**：都表现为 PDFIFO Δ=8 且 DQM 不再 pop；**差异**：Type B q161 有 core0 PC 逃逸（fw 已取走 PD 后写回 schedq/PD 槽失步 + 线程上下文异常），q162 时 core0 idle 且 q161 正常（说明 runner/update_fifo 线程活着但只服务 q161，**q162 的事件可能从未送进 g0 的 update-fifo/或送进后被静默丢弃**）。
- **H2（已被 boot dump 大幅削弱）：q162 的 schedq[2]/BBH_TX2 静态未初始化**——`M9MP[boot]` 显示 q162 的 schedq[2] 已 en=1/prefetch=0/bbhq=2/sched=2，BBH_TX2 的 `DDRCFG/PDBASE/PDSIZE/SBPMCFG` 与 BBH_TX1 完全相同，flow291 vport=2 已建，`qm_init` g0 `RNRCFG` task=1/bb=0 对 q162 同样适用。因此"BBH_TX2 未配置"不成立；若仍与 BBH_TX2 有关，只可能是**运行期** BBH_TX2 的 `RNRCFG_1/2`/`TXRSTCMD`（驱动与 CFE 启动后是否被正确设置、`bbh_tx_init` 的 `rnr_cfg` 在 run-time 才写）或 BBH_TX2 的 TCONT/RNR 目标配置（`rnr_cfg` 决定给哪个 BB_ID/TASK 送唤醒）与 q162 的 schedq 不匹配——未采样，需 E1 补读。
- **H3：与 PDFIFO 无关的 DQM 侧 stall**（DQM 队列 q162 的 `CFGA/CFGB`、`BUF_BASE/SIZE` 重定位不一致）：t2/t3 boot 时 DQM `tok=292`、HEAD=TAIL=110320 正常，前 13/14 帧正常 pop，之后停止 → 不支持"从未初始化"，但可能为 `DQMOL_CFGA` 的 `Q_SIZE` 或 `DDR` 缓冲边界在 33 帧后跨界（q162 初始 HEAD 非 0，与 q161 的 0 不同；t2/t3 的 q162 初始 HEAD=110320 来自 CFE `rdd_data_structures_init` 预置 ring 计数？需确认），但"33 帧后"在 4 次好 boot 中未复现，暂列次要。
- 与 Type B 的**关系**：两者最可能共享 **QM PD-FIFO 握手失步**这一层症状，但根因未必同一：Type B 是 core0 线程状态/上下文噪声（fw 侧），多口 q162 更可能落在 **q162 专属的 schedq[2]/BBH_TX2/flow291 初始化或映射**（H1/H2）。`m9-irq-recon` 的结论独立成立：stock CFE fw1 无 t3 中断合并，真中断需 PON fw1+core1 表移植——与本节问题无关，但说明**不要用"中断未合并"解释 q162 停摆**（q162 走 q0/update-fifo 路径，不依赖 t3 中断）。

### 9.5 最小取证清单（下一轮上板，只读；优先在 12–20s boot ARP burst 与 30–40s 首 ping 两个窗口）

1. **boot 后 ~3s（CFE 刚结束、驱动 probe 前）与 ~20s（首次 TX 前）**：`m0+0x1800..0x1840`（schedq[0..7] 全 8 项，取 w0/w1 原始 BE 字节）、`m0+0x1808/0x1810/0x1818` 的 `prefetch_pd`、`m0+0x1e00..0x1e50`（basic sched[0..7]）、`m0+0x2a28`（BBH_TX_QUEUE_ID entry0）、`m0+0x2a60..0x2a80`（global regs）、`m0+0x2a95`、`m0+0x2c00..0x2c40`（BBH_QUEUE_TABLE）。需要确认 q161/q162/q163 的 `prefetch_pd` 在**首次 TX 前**是否一致（0/1），以及 q162 的 `0x1810` 是否被 CFE 正确 enable（`bit4`）、`bbhq=2`、`sched=2`、`qbm=1`、`quantum=1`。
2. **BBH_TX2（tx_inst=2）**：`bcm6858_bbh_tx_inst(priv, 2)` 的 `RNRCFG_1/2`（0x000/0x004）、`DDRCFG`、`PDBASE`、`PDSIZE`、`SRAMPD`、`TXRSTCMD(0xb0)`、`clkgate`，与 BBH_TX1（实例 1）逐项对比；确认多口 lport2 真的走实例 2（`mp->bbh_tx_inst=2`）。当前 `m9z4` 只读实例 1，**必须改成按 lport 读**。
3. **每帧前后逐帧采样**（在 `bcm6858_hw_tx_port` 内或 `mp_tx` 循环里，每帧 1 次）：q162 DQM HEAD/TAIL/CFGB/CFGA、QM PDFIFO_PTR(q162)、schedq[2] w0、PD 槽 0/1 的有效位与 PD 内容（`m0+0x1440+16*k`），并记录"第几帧开始 HEAD 不动"（坏 boot 应在 32.7s/34.8s 附近）。
4. **秒级 TICK 增加**：QBH_TX2 计数、QM g0 全组（RNRC/QCFG/PD/UPD）、q162 DQM、q161 DQM、PDFIFO(q161/162/163)、以及 `PROF`（core0 IDLE/THR/CURR_THREAD）、`GLOBAL_CTRL/PC_STS`。
5. **失败瞬间的 dmesg**：`bcm6858_hw_tx_port` 内部 `ser`、`push/pop`、以及 CFE→驱动交接的 `S2` 全部配置行（t2/t3 已有 S2 行）。

### 9.6 下一步实验建议（按可行性排序；先只读取证，再考虑单变量修复）

- **E1（优先，零风险）**：补全 `m9z4`/`m9z5` 采样：BBH_TX2 全量寄存器 + schedq[0..6] 真实值（修 `stage3_tbl_check` 的 `q-160` 下标越界）+ 每帧 PDFIFO(q162) 变化；在坏 boot 时确认"**首帧后 PDFIFO 是否立即变 WR≠RD（Δ=8）**"还是"正常若干帧后再失步"（t2 日志已知 34.80s 起 pop 停，需确认 32.71s 首 ARP req 帧的 PDFIFO 状态）。这能区分 H1（首帧即失步）与 H3（33 帧后跨界）。
- **E2（单变量，低风险）**：坏 boot 现场只对 **q162 的 QM 侧**做 `QM_SW_RST_CTRL` bit12（`TM_FIFO_PTR_SW_RST`，qm+0x04=0x1000）或 `BBH_TX2 TXRSTCMD bit1`（`PDFIFORST`，实例 2 的 +0xb0=0x2），等待 100ms 后看 q162 `PDFIFO_PTR` 是否恢复 WR==RD、DQM 是否重新 pop（**不要**再对 q161/实例 1 做，避免打断正常的 keepalive；先前 `btxrst` 只写实例 1 所以无效）。若无效，再试 `QM_SW_RST_CTRL` bit1/2（DQM_POP/REORDER_CREDIT 对应位）或整个 0x1fff，但需评估对 q161 的影响。
- **E3（单变量，中风险）**：对照 CFE `qm_init`（g0 配置 `pd_fifo_size_size2/upd_fifo_size_size8`、`rnr_bb_id=get_ds_tm_rnr_id(BBH_ID_XLMAC1_0_RGMII)`、`rnr_task=UPDATE_FIFO=1`）与 `bbh_tx_init`（LAN2/3 的 `rnr_cfg`；`data_path_init.c:854-855,907-915`），在驱动 probe 里**只补 BBH_TX2 / schedq[2] 缺失字段**（先读后写、保持 q161 不动）；若坏 boot 变好则 H2 坐实。
- **E4（中风险）**：多口初始化时对 q162/q163 的 schedq 做"显式关闭→使能"并确保 `prefetch_pd=0` 与 PD 槽初态一致（`0x1810` bit4=0→清 PD 槽→bit4=1）；因为 Type B 里 `0x1808` 的 prefetch_pd 也会被 fw 翻转，**不要**把静态值 0/1 当配置写死（单帧采样可翻转）。
- **E5（低优先，仅确认性）**：启动顺序——先等 core0 idle 再使能 q162 的 flow（`flow=291`）；若 E1 显示首帧即失步且 core0 有瞬时唤醒，则考虑在使能 q162 前等 `IDLE=1/THR=5/PC=0x115`。Type B 的 `top1a` 只解决 LAN1，q162 不依赖它。
- **不建议**：直接对 q162 反复写 PDFIFO/`0x1810`（已知无效且会干扰 fw 状态）；用 stock CFE 旧 fw2 做 q257 bypass（§7/§8 已证不可行）；用"中断合并"解释（`m9-irq-recon` 已排除）。

### 9.7 本节新增引用

- 日志：`port/owrt-test/logs/board-m9w28c-{t2,t3,t4,t5,t6}.log`（`m9w27 TBL` @3.1s、`m9w27 mp_tx` @69/75s、`m9z5 TICK` 每秒、`m9z4 TICK`、`Stage3 S2`、`m9y TX[skb]`、`RXVP`）；解析脚本 `/tmp/txw/parse2.py`、`/tmp/txw/tl.py`。
- 驱动：`.../bcm6858_xrdp_main.c` — 多口表 `:662-685`；`bcm6858_mp_txlport()` `:712-722`；`stage3_tbl_check` `:2258-2281`（schedq 读下标 bug）；`m9w27_mp_tx` `:4085-4180`；`btxrst` `:4249-4261`（仅实例 1）；`bcm6858_stage3_tick` `:2993-3015`（仅 BBH_TX1）；`bcm6858_hw_tx_port` `:4438-4600`；`bcm6858_hw_tx` `:4602-4607`。
- 字段/常量：`XRDP_AG.h:1258-1276 (QM_PDFIFO_PTR), 1278-1290 (QM_UPDATE_FIFO_PTR), 2288-2352 (BBH_TX TXRSTCMD)`；`XRDP_QM_GPL_AG.c:1184-1200`；`XRDP_QM_AG.c:8770-8810 (TXRSTCMD 描述), 4852/4890`；`port/xrdp/gen-src/rdp_subsystem/XRDP_AG.h`（同字段 gen-src 版本）。
- CFE：`rdd_init.c:205-208,217-280`（LAN1..7 线程 5..11 上下文）；`rdd_runner_defs_auto.h:42-46`（PD_FIFO 320 项/0x1400）；`data_path_init.c:854-855,907-915,1755`（bbh tx rnr_cfg）；`dev_bcm63xx_eth_impl3.c:330`（schedq 160..166）。
- 历史对照：`board-p122.log`（M8 UBUS hang q268 0x109/0x901）、`board-m9w10-t1_full.log`/`t2`（Type B q161 0x901/0x109）；`docs/plans/M9-stage3-board-log.md` §39；`docs/plans/M9-stage3b-rx-results.md` §6.18；`docs/plans/m9-fw0-recon.md`；`docs/plans/m9-irq-recon.md`。

## 10. 五期：q162 停摆的 fw0 级机理（m9w33b / m9w33b2 逐帧 MON、PDFIFO 四相位、thread6 首帧后失活）

> 依据：`board-m9w33b-t1.log`（坏，8 次冷启唯一坏例）+ `t2/t4/t5/t6`（好）；`board-m9w33b2-t1.log`（坏）+ `t2/t3`（好）；`board-m9w33b2-recovery-snap.txt`（坏现场只读快照）；`docs/plans/M9-stage3-board-log.md` §42–§44。本轮新增的 250 ms `txmon`（`MON ...` 行）与 `txdiag` 把 q162 停摆逐帧定位到 **core0 thread 6 (LAN2) 只运行了 1 帧**。

### 10.1 关键新事实（本轮新取证，均为只读）

1. **thread 6 (LAN2/lport2) 只跑了一次**：坏 boot t1 在首帧 ping 时刻（24.751 s）`PROF=0x1a000`（IDLE=1, THR=6, PC=0x215，位于 fw0 `tx_task` 内部），此后所有 MON/diag 采样都是 `PROF=0x16000`（IDLE=1, THR=5, PC ∈ {0x13c,0x1ff,0x23b,0x388,0x39a}），**再无 THR=6**。好 boot t4 在同位置多次看到 `PROF=0x1a000`（25.071、25.951 等）。
2. **PDFIFO_PTR 是 4 相 2-bit 计数器**（§9.3 的修正，见 10.2）：健康 boot 只出现 `0x0000 / 0x0101 / 0x0808 / 0x0909` 四个值，而坏 boot 出现 `0x0901 / 0x0900`（WR 推进而 RD 不动）。
3. **PD 的字节计数从 bad boot 的第一批帧起就是错的**：t1 的 10 帧 boot burst 总长 1484 B，好 boot `BBH_TX2 SRAMBYTE=1484`，坏 boot `=820`；首帧 ping（60 B）在坏 boot 计为 `SRAMBYTE=0`（`SRAMPD=1`）；m9w33b2-t1 的 11 个 PD 只有 782 B。好 boot 的 SRAMBYTE 恒等于 TX 长度之和（1484 / 2586 / 2466）。
4. **q162 的 QM/DQM/schedq 静态配置与好 boot 完全一致**，且 QM 的 `SW_RST_CTRL=0`、`EGRESS_FLUSH_QUEUE=0`，`schedq[2]=0x01020210`，`0x2c08` = `0x000424ef`（dest=36=BB_ID_TX_XLMAC0_2_1G）。

### 10.2 `QM_PDFIFO_PTR` 的四相位计数器（修正 §9.3，重要）

- 字段：`WR_PTR = p & 0xf`（4 bit@bit0）、`RD_PTR = (p >> 8) & 0xf`（4 bit@bit8）（`XRDP_AG.h:1258-1276`；§9.3 已列）。
- 实测健康取值只有 4 种 nibble：`0, 1, 8, 9`。解码：`state(n) = ((n >> 3) & 1) * 2 + (n & 1)`（即 2-bit 计数器：LSB 在 bit0，MSB 在 bit3）：
  | nibble | 0 | 1 | 8 | 9 |
  |---|---|---|---|---|
  | state | 0 | 1 | 2 | 3 |
- 每写入/读出 1 个 PD，state +1 (mod 4)。**占用 = (state(WR) − state(RD)) mod 4**，`PDFIFO size=2`（`qm_pd_fifo_size_size2` 编码 0，CFE `qm_init` 与板上 g0 `PDFIFO_CFG=0`）→ 满 = 2。
- 证据（t4 好 boot，q162）：24.80 `0x0808` (2,2) → 25.07 首 ping 后 `0x0000` (0,0) → 25.95 `0x0101` (1,1) → 26.93 `0x0909` (3,3) → 27.82 `0x0101` → 28.66 `0x0808` → …（循环 4 相）；t1 坏 boot：burst 后 `0x0808` (2,2) → 24.75 首帧后 `0x0909` (3,3) → 25.94 `0x0900` (WR=0, RD=3，占 1) → 27.05 `0x0901` (WR=1, RD=3，占 2=满) → 冻结。
- 因此坏 boot 的 `0x901` = **2 槽满**（不是"欠 8 个"）；`0x109`（Type B 老现场）、`0x109`（M8 UBUS hang q268）同解：都是满。§9.3 "隐含 max 8 / Δ=8" 的说法作废，改为"Δ mod 4 = 占用；满=2"。

### 10.3 t1 坏 boot 的逐帧轨迹（250 ms MON + txdiag）

| 时刻 (s) | q162 hd (DQM) | q162 PDFIFO | 其它 | 判读 |
|---|---|---|---|---|
| 3.15 (boot) | 110320 | `0x0000` (0,0) | schedq[2]=01020210 | 空 |
| 23.21 (burst 后) | 110360 | `0x0808` (2,2) | BBH_TX2 10 PD / **820 B**（异常）| 10 帧全过 DQM；thread6 在 burst 期间工作过（10 次） |
| 23.57 | 110360 | `0x0808` | c0 `0x23b/0x16000` | 空、THR=5 |
| 24.45 | 110360 | `0x0808` | | |
| **24.751** | **110364** (+4) | `0x0909` (3,3) | **`PROF=0x1a000` THR=6, PC=0x215**；`schedq[2]=0x01020230`；`0x2a28=0x00360300` | **首帧：QM pop → 写 PD → thread6 运行、消费、翻转 prefetch_pd 0→1、回 RD=3** |
| 25.94 | 110368 (+4) | `0x0900` (WR 3→0, RD=3) | TV(q162)=1 | 第 2 帧被 QM 写入 PDFIFO；**thread6 未运行**（RD 不动） |
| 27.05 | 110372 (+4) | `0x0901` (WR 0→1, RD=3) | | 第 3 帧被写入 → 满（占 2） |
| ≥28.5 | **110372 冻结** | **`0x0901` 冻结** | `tl` 持续 +4/帧；`NE=0x4 PR=0x4`；`TV=15/1014 DV=13/894`；`push 82302 / pop 82289` | QM 因满停止 pop；DQM 积压 |
| 33.44 / 43.06 / 70.7 | 110372 | `0x0901` | `PROF=0x16000`；`SW_RST=0`、`EFL=0`；BBH_TX2 `1 PD / 0 B`；q161 正常 | thread6 直至停止仍不再运行 |

- **首帧完整走通**（hd+4、WR/RD 2→3、prefetch 0→1、thread6 执行 PC=0x215）说明 q162 的路由/描述符/映射/唤醒**在首次触发时是对的**；**第 2 帧起 thread6 不再被唤醒**。同样特征在 m9w33b2-t1 复现（26.60 s 首帧 60 B → 29.83 s 起 `ser=1`、q162 `0x901`、`hd=110372` 冻结、TV−DV=2 帧）。
- 好 boot t4 的 PDFIFO 在 24.80→33.08 间循环 `0808→0000→0000→0101→0909→0101→0808→0909→0101→…`；`schedq[2]` 30↔10 间翻转；`PROF` 多次 0x1a000。
- **与 LAN1 Type B 的区别**：Type B（q161）坏 boot 时 core0 处于 PC 逃逸（`PROF=0x6000` THR=1，PC 扫 0x1b1..0x1fed）；多口 q162 坏 boot 的 core0 健康（IDLE=1/THR=5 轮转），只是 **LAN2 的 tx_task（thread6）在首帧后没有被再唤醒**。两者共享"该队列 LAN thread 首帧后停止 → PDFIFO 满 → QM 停 pop"这一段末梢，但故障点不同层（Type B：core0/thread1 上下文损坏；多口：thread6 唤醒/BBH_TX2 侧）。

### 10.4 新线索：坏 boot 的 PD 字节数从一开始就错（820 vs 1484、0 B vs 60 B）

- t1：burst 10 PD = 820 B（好 1484 B）；首帧 ping 60 B → `SRAMBYTE=0`（`SRAMPD=1`）；m9w33b2-t1：11 PD = 782 B（好 11 PD 应为 1484+60=1544）。
- 好 boot 中 `SRAMBYTE` 严格等于窗口内 `m9y TX[skb] len=` 之和（t4：10/1484、26/2586；t5：10/1484、26/2586；t4 70.6：24/2466），**不是** payload 折扣、也不是清除竞争。
- 推论：坏 boot 下 **QM pop 写进 PDFIFO 的 PD 的字节计数字段就是错的**（至少首帧=0）。该字段随 PD 交给 fw0 `tx_task`，再由 `bb_msg cmd=0x01` 送 BBH_TX2。

### 10.5 机理假设（按证据强度排序）

- **H10-A（首要）：首帧（或早期帧）PD 字节数=0/偏小 → BBH_TX2 走"0 字节 PD"完成路径，不再对 thread6 发下一次唤醒。** 依据：① 只有 thread6 停（core0/thread1/thread5 全活）；② 首帧后 PDFIFO 的 RD 不再动（fw 未被唤醒或未处理）；③ BBH_TX2 侧只记到 `SRAMPD=1 / SRAMBYTE=0`，且早期 burst 已少计字节；④ 唤醒路径：thread6 由 **BBH_TX2 的 RNR 接口**唤醒（CFE `data_path_init.c:670-717` `bbh_tx_init()` 对实例/`bbh_id=2`：`rnr_src_id=get_ds_tm_rnr_id()`→core0，`task_number=LAN0_THREAD+bbh_id=6`，`ptr_addr=(0x1d40+2*8)>>3=0x3aa`，`tcont_addr=0x2a28>>3=0x545`；对应 `RNRCFG_1=0x00000545`、`RNRCFG_2=0x000603aa`，TASK=6）。0 字节 PD 若跳过"egress 完成/计数更新"，BBH_TX2 侧的 next-wake 就永不触发。
- **H10-B（次要）：唤醒丢失/竞争**：thread6 处理完首帧后经 `ctx_sleep 0x178,7` 入睡，与 BBH_TX2 的下一次 doorbell 撞车（runner 的 ctx_sleep/wake 无丢失唤醒保护，Type B 的 thread1 上下文损坏亦属此类脆性）。若是本项，**主机向 core0 CPU_WAKEUP 写 thread 6 应能把它踢起来**（见 10.6 的 T1 试验）。
- **H10-C（次要）：prefetch_pd 与 QM WR 槽错位**：fw0 `tx_task` 用 `schedq[2]` 的 prefetch_pd（w116 拼槽位）读 PD；若 QM 写槽与 fw 读槽错位，会读到旧/空 PD（字节=0、valid=0）。坏 boot 中 prefetch 停在 1（`0x30`），而 QM 说 WR 停在 1 —— **两者恰好同相**（说明 1 是写槽、fw 读的是另一个），需直接 dump PD 槽 verify。
- 仍未知：**为什么坏 boot 的 PD 字节数会错**（host 描述符 → QM pop → PD 这条链上哪一步依赖了坏 boot 的时序/未初始化状态）。schedq[0..3]/BBH_QUEUE 表/QM g0 配置在好/坏 boot 字节级相同，故怀疑点在 QM pop 读取描述符的时机或 QM 内部初始状态（非配置）。

### 10.6 最小只读取证清单（坏 boot 现场保留时可立即做；全部只读）

> 注意：**QM 0x630..0x7ff 是空洞**（`0x82100660` 读 → synchronous external abort panic，见 §44）；只读 QM 0x000..0x62c 或用已定址的 `0x6000+q*4` / 0x2000/0x3000/0x6500，不要整段扫。

1. **boot 后一次性**（core0 MEM0 字节偏移，经 `mw 0 <off>`）：`0x1800..0x1838`（schedq 0..6）、`0x0000..0x0080`（PD FIFO 表：q162 两槽在 `+0x40`、`+0x50`，各 16 B，4×u32）、`0x1d40..0x1d60`（BBH egress counter 表）、`0x2a28`、`0x2a40..0x2a4c`、`0x2a80..0x2a94`、`0x2a95`。
2. **首 ping 窗口 50 ms 轮询 5 s**：core0 `PC_STS(0x5c)` 的 PC、`PROF(0xb0)` THR/IDLE；q162 的 `hd/tl`、`PDFIFO_PTR`、`schedq[2]`（`mw 0 0x1810`）；`SRAMPD/SRAMBYTE`（BBH_TX2）。目的：确认 thread6 帧间是否短暂进入（是否"没醒"还是"醒了一下没出活"）。
3. **首帧后立刻 dump PD 槽**（`mw 0 0x40` ×4 words、`mw 0 0x50` ×4 words）：核对 valid 位（bit31）与字节计数字段是否 60/98 —— 直接验证 H10-C / H10-A。
4. **T1 试验（首推，最低风险）**：坏 boot 停摆现场，只写 **core0 RNR `CPU_WAKEUP`（core+0x04 = 6；更正：偏移是 +0x04 不是 +0x2c，见 §11.5）**（即 `rw 0 0x04 6`；等价于已有 `wake 0 6`）。若 thread6 被踢起（PROF 立即 0x1a000、PDFIFO RD 前进到 1、DQM hd 恢复、ping 通）→ **H10-B（丢唤醒）坐实**，且这是可用的临时恢复/规避手段；不影响 q161/core2 现有状态（写 CPU_WAKEUP 是驱动对 core2 已用的机制）。
5. 若 T1 无效：读 `PC_STS`/`PROF` 确认 thread6 是否曾短暂运行；再考虑 `BBH_TX2` 实例 2 的 `TXRSTCMD` bit1（`PDFIFORST`，`0x82d080b0=0x2`）或 QM `0x04` bit12（仅这两者之一，且只做一次；注意 §30 已知 `qm 0x04 bit12` 对 RX 有毒，**会杀 RX**，要先评估或直接放弃此路）。
6. `m9w33b2-t1-snap.txt` 里已有静态快照（`schedq[2]` 10/10 恒 `0x30`；`q161` 持续翻转；`q161-old tx_att total=1453 ok=1453 ser=2685`）。

### 10.7 可试修复（按可行性排序）

- **F1（诊断兼临时规避，首推）**：在 TX 路径对 lport≥2 的每次提交后，主机写 **core0 RNR CPU_WAKEUP = 6**（core+0x04=6）。依据 10.5 H10-B：若是唤醒丢失，则一写即活（T1 可现场验证）。风险：若 thread6 实际在运行/睡眠态，写 CPU_WAKEUP 一般只是置"待运行"位（CFE `rdd_cpu_ring.c` 对 core2 就是这么用）；如 T1 试验显示无副作用即可采用。**仅在坏 boot 现场先试，不先改代码。**
- **F2（根因方向 A）**：查"PD 字节数为什么错"——dump 首帧的 DQM 描述符（host 写的 16 B）与 QM 写出的 PD 槽，逐字段比对 60 B 帧在好/坏 boot 的差异。定位到 host 描述符字段（如 length 字段位置）与 QM pop 期望的布局是否受 `first_level_q=162` / 多口配置影响。若找到 host 侧字段错误，属可改代码的确定修复。
- **F3（根因方向 B）**：若 T1 证明是丢唤醒：在驱动侧给 lport2/3 的 TX 加唤醒保险 → 每次 `hw_tx` 后对 core0 thread6（lport2）/ thread7（lport3）CPU_WAKEUP；或让 BBH_TX2 的唤醒更可靠（可能涉及 QM g0 的 `rnr_task`/`UPD` 表，风险高，不建议先动）。
- **F4（不改代码的规避）**：在好 boot 后立刻用 `mp_tx 2` 预热 q162 一小批帧，看是否"越过"首帧异常（若 H10-A 的 0 字节首帧只在特定首帧条件出现，可能可绕过）。低成本、可试。
- **F5（不建议）**：QM SW_RST 整体复位（会打断 q161/keepalive、且 §30 已证 bit12 杀 RX）；修改 stock CFE fw0（无工具链，见 `m9-fw0-recon.md` §4）。
- **明确排除**：QM/DQM/schedq/BBH_TX2 静态配置错误（好/坏 boot 逐字节相同，且 g0/g3/g8/q161 路径全正常）；`0x2a28` 静态配置（是 fw 运行时 TCONT 字节计数，写回无效）；中断合并（`m9-irq-recon.md` 已排除）；多口表映射（q162 首帧成功走通）。

### 10.8 本轮新增引用

- 日志：`port/owrt-test/logs/board-m9w33b-{t1..t8}.log`、`board-m9w33b2-{t1,t2,t3}.log`、`board-m9w33b2-recovery-snap.txt`、`board-m9w33b2-serial.log`；分析脚本 `/tmp/txw/*.py`。
- 驱动：`.../bcm6858_xrdp_main.c` — `bcm6858_m9w33_txmon_sample` `:4311-4355`（含 `sq[0..2]` 读 `m0+0x1800+(i+1)*8`、`qid=0x2a28/0x2a2c`、`upd=0x2a40/0x2a44`、`rst=qm+0x04`、`efl=qm+0x11c`）；`bcm6858_m9w33_txmon_work` `:4358-4380`；`bcm6858_m9w33_txdiag_work`（`txdiag [lport]`）；`m9w33` 诊断命令；`A7` schedq 解码 `:4060-4072`（b0 bit4 en/bit5 prefetch/bit6 block/bit7 rl_en；b1[5:0] bbhq；b2 sched；b3 qbm；w1 byte0 rl_idx / byte1 quantum / u16@2 deficit）。
- 位域/宏：`CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_data_structures_auto.h:461-486`（调度队列描述符，byte0 bit5=prefetch_pd）、`:503`（`PREFETCH_PD_READ = FIELD_MREAD_8(p, 5, 1, r)`）、`:3950-3980`（BB_ID 枚举：27=QM_RNR_GRID，34=TX_XLMAC0_1_2P5G，36=TX_XLMAC0_2_1G，38=TX_XLMAC0_3_1G，40=TX_XLMAC1_0_RGMII，…）；**新版（gen-src / PON）布局为 bit7**：`vendor/broadcom-sdk/rdp/projects/PON_6858/drivers/rdd/rdd_data_structures_auto.h:718-724`、`port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:724`（`FIELD_MREAD_8(p, 7, 1, r)`）——**切勿用 gen-src/PON 宏解析 CFE fw0 的 DS 表**。
- CFE 线程上下文：`CFE.../drivers/rdd/rdd_init.c:205-208,217-280`（t1 update_fifo 0x548；t2 flush 0x45c；**t4..t10 = LAN0..LAN6**：r16=0x178<<16、r12=(0x1d40+i*8)<<16、r11=BB_ID|0x1400<<16、r10=0|0x2000<<16、r9=0x1800<<16、r8=(0x2c00+i*sizeof(BBH_QUEUE_DESC))|0x1e00<<16 → LAN2=thread6、r8=0x2c08、r12=0x1d50、r11=BB_ID 36）；`rdd_data_structures_auto.h:461-486`（BBH_QUEUE 项 dest：0x2c00 读出 40/34/36/38/32/42/44/52）。
- BBH_TX rnr_cfg：`CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdp_subsystem/BCM6858/data_path_init.c:655-717`（`get_ds_tm_rnr_id`, `tcont_addr=0x2a28>>3=0x545`, `ptr_addr=(0x1d40+i*8)>>3`, `task=LAN0_THREAD+i`，i∈{0,4} 特殊规则 `(4-i)`）；板上 `BBH_TX1 RNRCFG_1=0x00000545 RNRCFG_2=0x000503a9`（TASK=5）；实例 2 应为 `0x00000545 / 0x000603aa`（TASK=6）。
- QM：`XRDP_AG.h:1258-1276`（PDFIFO_PTR WR[3:0]/RD[11:8]）、`:1278-1290`（UPDATE_FIFO_PTR WR[8:0]/RD[15:9]）、`:1291-1310`（QM_RUNNER_GRP_PDFIFO_CONFIG：BASE_ADDR[13:3] mask 0x3ff8、SIZE[17:16] mask 0x00030000）；`XRDP_QM_AG.c:4852/4890`（PDFIFO/UPDATE_FIFO_PTR get 实现）；`qm_pd_fifo_size_t` 0=2/1=4/2=8。
- BBH_TX 计数：`XRDP_BBH_TX_AG.c:3086/3105/3426/3464`（SRAMPD/SRAMPKT/SRAMBYTE/DDRPD 等，clear-on-read）；`XRDP_BBH_TX_ADDRS` 8 实例 `0x82d00000+0x4000*inst`。
- 历史对照：`board-m9w10-t1_full.log`（q161 0x901/0x109）、`board-p122.log`（M8 q268 0x109）、`docs/plans/m9-fw0-recon.md`（fw0 线程/唤醒链、路线 A/B）、`docs/plans/m9-irq-recon.md`（fw1 无 t3 中断合并）、`docs/plans/M9-stage3-board-log.md` §42–§44、`docs/plans/M9-stage3b-rx-results.md` §6.18。


### 10.9 附：BBH_TX RNRCFG 与线程映射核对（交叉验证唤醒路径）

- CFE `data_path_init.c:670-717` `bbh_tx_init()` 对每个 `bbh_id`（= BBH_TX 实例号 0..7）设置：
  - `rnr_cfg[0].rnr_src_id = get_ds_tm_rnr_id(bbh_id)`（非 G9991 时为 `get_runner_idx(ds_tm_runner_image)` = core0）；
  - `tcont_addr = 0x2a28 >> 3 = 0x545`（`IMAGE_0_DS_TM_BBH_TX_QUEUE_ID_TABLE_ADDRESS >> 3`）；
  - `ptr_addr = (0x1d40 + bbh_id * 8) >> 3`（`bbh_id` 为 0 或 4 时用 `(0x1d40 + (4 - bbh_id) * 8) >> 3`）；
  - `task_number = LAN0_THREAD + bbh_id`（LAN0_THREAD=4；`bbh_id` 为 0/4 时 `4 + (4 - bbh_id)`）。
- 板上实测交叉验证（`board-m9w33b-t1.log`）：`Stage1.5 BBH_TX DEC RNRCFG_2: PTRADDR=0x3ac TASK=8` = 实例 0（bbh_id=0 特殊规则：`(0x1d40 + 4*8)>>3 = 0x3ac`，task 4+4=8）；`Stage3 BBH_TX1 pre: RNRCFG_1=0x00000545 RNRCFG_2=0x000503a9` = 实例 1（bbh_id=1：ptr `(0x1d40+8)>>3 = 0x3a9`，task 4+1=5）。两者都正好落在 CFE 公式上。
- **BBH_TX2 应为 `RNRCFG_1=0x00000545`、`RNRCFG_2=0x000603aa`**（bbh_id=2：ptr `(0x1d40+16)>>3 = 0x3aa`，task 6 = LAN2 thread 6）；M9 驱动**不写** BBH_TX 的 0x10/0x18（全文件仅 `tx+0x2c/0x34/0xb0/DBGSEL` 的写），因此该值来自 CFE，应与好 boot 相同。**下一轮坏 boot 现场建议补读 `tx2+0x10`、`tx2+0x18` 确认**（目前日志只打印了 TX1）。
- 该公式同时说明：**thread6 = LAN2 = BBH_TX2 的唤醒目标**，与 `PROF=0x1a000 (THR=6)` 一致；因此"thread6 首帧后再不运行"就是 BBH_TX2 侧没有再把 `task 6` 唤起来（H10-A/B 的落点）。

---

## 11. §11 fw0 的 PD 读取布局、T1(wake=6) 的"2 PD / SRAMBYTE=0"与 thread6 唤醒判据（§11 三期二：纯日志+源码）

> 只读分析，未上板、未改代码。回答 lead 在 m06186 / m06322 / m06347 提的三问。所有字段位号以 `CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_data_structures_auto.h` 的 `RDD_PROCESSING_TX_DESCRIPTOR_DTS`（:47-157）与字段宏（:187-311）为准（`PON_6858/.../rdd_data_structures_auto.h:276-386` 逐字段同构）。

### 11.1 三问速答

1. **槽里的 bytes 2..3（BE `0x003c`）既不是长度、也不是队列号**：它是 BE 字 w0 的 [15:0] = `{first_level_q[15:7], flag_1588[6], coherent[5], hn[4:0]}`。观察槽解码：`first_level_q=0, flag_1588=0, coherent=1, hn=28`（0x3c = 0x20|0x1c）。**长度字段是 w1[13:0]（bytes 6..7）= `0x12 = 18`**，不是 60。
   - 全 16 B 里唯一等于 60 的是 **w3[26:18]（payload_offset_or_abs_1 的低 9 位）= 0x03c**；而 fw0 的 **agg_pd=1 分支**（w123 `bclr r21,31` 不跳）正好把 `w3[26:18]` 取进 r25（w126）并 `+4`（w136-143：`(w3[29:28]+1)<<2`）→ r25=64=60+4。**非 agg 分支**（w150-162）取 `w1[13:0]`（w151 `ext r25, r19, 14, 0, 0`）再 `+4`（w162）。
   - 结论：现有 PD 是 **agg_pd=1**，fw0 用 `w3[26:18]`（=60）当帧长；`w1[13:0]=18` 在这类 PD 里不是帧长（很可能是 `serial_num/bn_num` 邻域的另一个量或硬件填的"header/tag 长度"，无文档）。**要以一次"长度 ≠60 的 PD 槽样本"定案**（见 11.4 E4）。
2. **"2 PD 出、SRAMBYTE=0"**：`SRAMPD/SRAMPKT` = "number of packets transmitted from the SRAM"（`port/xrdp/gen-src/rdp_subsystem/XRDP_BBH_TX_AG.c:3082-3098 / 3426-3445`），`SRAMBYTE` = "number of transmitted bytes from the SRAM"（`:3464-3470`），另有 `DDRPD/DDRPKT/DDRBYTE` 计 DDR 侧、`LENERR` 计长度错。T1 后 BBH_TX2 读到 `SRAMPD=SRAMPKT=2, SRAMBYTE=0, DDRPD=0, LENERR=0, PDDROP=0`。→ **BBH_TX2 确实"发出了 2 个包"，但字节数是 0**；这不是 `target_mem` 口径问题（DDR 计数同为 0），而是它收到的 2 条 PD 的**长度是 0**。原因可从 fw0 的发送指令直接看出：w192 `bb_msg r20, r11, r18, b14=1, b13=0, cmd=0x01` 只把 **w0(valid 已被 w121 清掉) 和 w2** 两个 32-bit 词发给 BBH_TX（r11 = 目标 = `BB_ID_TX_XLMAC0_x_y_G | COMPLEX_SCHEDULER_TABLE_DS<<16`；依据：CFE 上下文 `rdd_init.c:217-280` 预置 r11 为该组合），**w1(packet_length) 与 w3 并没有进这条消息**。BBH_TX2 若按 [bb_msg data0/data1] 解出的长度为 0 → 发 2 个 0 字节包（ping 0/5 吻合）。→ 需要下一轮读 BBH_TX2 的 0x700 区（全 13 个计数）确认（E1）。
   - 注：`bb_msg` 三寄存器的角色（rA=data0, rB=target, rC=data1）是从 w192/w147/w161 的对照推断（r11/r26(=0x1b=BB_ID_QM_RNR_GRID) 都是 BB_ID 型）；工具 `rnr-asm.py` 未给出该语义，属**推断**。
3. **thread6 唤醒/运行判据 + 取证清单 + 单变量实验**：见 11.4。核心判据：`PROF(0xb0).CURR_THREAD_NUM[17:14]` 应为 6、`IDLE_NO_ACTIVE_TASK bit13` 应为 0、`PC_STS(0x5c)` 应落在 `tx_task` 代码窗口（fw0 word 94..~232 = 0x5e..0xe8 左右）；`CPU_WAKEUP(0x04)` **不自清**（只是"最后写入值"：t1 现场 `c0 WK=0`、wake 后 `WK=6` 一直保持；c2 WK=3 也保持），不能拿回读当"唤醒已消费"的证据。T1 已证明：wake=6 后 **thread6 真的跑过一次**（BBH_TX2 SRAMPD=2），随后 DQM push 继续涨、HEAD 停 → 丢唤醒/只醒一轮。T1 后 `PROF=0x16000`（THR=5、IDLE=1）全程未出现 THR=6。

### 11.2 PD 槽（16 B）字节表与现场解码

**写入方/读取方**（权威）：`RDD_PROCESSING_TX_DESCRIPTOR_DTS`（16 B，**big-endian**：字节 [b0 b1 b2 b3] 读作 BE word 0x b0b1b2b3；rnr MEM 是 BE，已由 schedq `prefetch_pd`=byte0 bit5 ⇔ fw0 `xoris 0x20000000` 证）。

| 字节 | 字 | 字段（位） |
|---|---|---|
| 0 | w0 | valid(31) headroom(30) dont_agg(29) mc_copy(28) reprocess(27) color(26) force_copy(25) second_level_q[8](24) |
| 1 | w0 | second_level_q[7:0](23:16) |
| 2 | w0 | first_level_q[8:0](15:7)（=byte2 bit7 起 9 位） |
| 3 | w0 | flag_1588(6) coherent(5) hn[4:0](4:0)  ← **bytes 2..3 = first_level_q + flag_1588 + coherent + hn** |
| 4-5 | w1 | serial_num[9:0](31:22) priority(21) bn_num[6:0](20:14) |
| 6-7 | w1 | **packet_length[13:0]**(13:0) |
| 8 | w2 | drop(31) target_mem_1(30) mcst_bcst[1:0](29:28) ingress_cong(27) lan(26) ingress_port[7](25) |
| 9 | w2 | ingress_port[6:0](24:18) union3[17](17) |
| 10-11 | w2 | union3[16:0] / bn1_first / abs3 |
| 12 | w3 | agg_pd(31) target_mem_0(30) abs(29) payload_offset[10:9](28:27) |
| 13 | w3 | payload_offset[8:1](26:19) |
| 14 | w3 | payload_offset[0](18) bn0[17:11](17:11) |
| 15 | w3 | bn0[10:0](10:0) |

现场（`board-m9w33b2-t1b-pd-raw.txt`、`-t1b-mem0-read.txt`；`/proc/bcmro` 读，字节为内存顺序）：

| 槽 | 16 B 字节 | w0 | w1 | w2 | w3 |
|---|---|---|---|---|---|
| q162 A (0x40) | `80 00 00 3c 00 00 00 12 00 00 00 00 c8 f0 00 81` | 0x8000003c | 0x12 | 0 | 0xc8f00081 |
| q162 B (0x50) | `80 00 00 3c 00 00 00 12 00 00 00 00 c8 f0 00 80` | 0x8000003c | 0x12 | 0 | 0xc8f00080 |
| q161 A/B (0x20/0x30) | `00 00 00 00 00 00 00 12 00 00 00 00 c8 f0 00 c5`（前次 0x99） | 0 | 0x12 | 0 | 0xc8f000c5 |
| q160 (0x00-0x1f)、q163 (0x60-0x7f) | 全 0（空） | | | | |

解码：
- q162：`valid=1, headroom=0, dont_agg=0, mc_copy=0, reprocess=0, color=0, force_copy=0, second_level_q=0, first_level_q=0, flag_1588=0, coherent=1, hn=28`；`serial_num=0, priority=0, bn_num=0, packet_length=18`；`drop=0, target_mem_1=0, lan=0, ingress_port=0, union3=0`；`agg_pd=1, target_mem_0=1, abs=0, payload_offset=0x23c, bn0=0x81/0x80`。
- q161 残留：w0=0（fw0 w122 `st.w r0,[r10]` 消费后清 valid/w0）；w1=0x12、w2=0、w3=0xc8f000c5/0x99（bn0 随帧变）→ **模板字段（w1=0x12、w2=0、w3=0xc8f000xx）与 q162 完全相同**，差别只有 w0（q161 被清成 0）与 bn0 数值。
- 槽位置 = `0x0000 + (q−160)*32 + slot*16`（q160:0x00-0x1f，q161:0x20-0x3f，q162:0x40-0x5f，q163:0x60-0x7f），slot = 该队列上一次的 `prefetch_pd`。与 CFE qm_init g10 的 `sizeof(RDD_PROCESSING_TX_DESCRIPTOR_DTS)*(ds_end−ds_start+1)>>3`（`data_path_init.c:2105`）一致。
- 参考构造代码（firmware 侧权威用法）：`CFE-0034-source/sdkroot/rdp/firmware/spdsvc/xrdp/rdd_spdsvc.c:179-224`（`processing_tx_pd.valid=1; first_level_q=cpu_tx->first_level_q; packet_length=length; lan=...; ingress_port=...; abs=1; buffer_number_0_or_abs_0=phys&0x3ffff; payload_offset_or_abs_1=(phys>>18)&0x7ff; union3=(phys>>29)&0x7`）。主机 ring 描述符侧：`firmware/cpu/xrdp/rdd_cpu_tx.h:86-118`、`rdd_cpu_tx_ring.c:107-147`（`ABS=1, PACKET_LENGTH=length, FIRST_LEVEL_Q=160+tx_port, DO_NOT_RECYCLE=1, LAN=1, ABS_DATA0=phys&0x3ffff, ABS_DATA1=(phys>>18)&0x3fffff, SBPM_COPY=1, VALID=1`）。
- **与参考构造的差异**：现场槽里 `first_level_q=0`（期望 162）、`packet_length=18`（期望 60）、`abs=0`、`agg_pd=1`、`target_mem_0=1`、`coherent=1`、`hn=28`。这些位不是主机 ring 描述符的字段（ring 里没有 agg_pd/coherent/hn/target_mem_0），应是 **QM/dispatcher 把 ring descriptor 转成 processing PD 时填的**；`agg_pd=1` + `coherent=1` + `hn=28` + `first_level_q=0` 是硬件填法，**好流量的 w0 已被 fw0 清掉，无法对照**；好 q161 残留与坏 q162 在 w1..w3 上同模板 → 现有样本不足以说"坏 PD 字段异常"。
- **`prefetch_pd` 的再校正**（修正 §10 一处措辞）：fw0 每检查一次队列就会**先翻转再读槽**（w116-118 读 desc→取旧 prefetch→翻转写回；w119 用旧 prefetch 选槽读 PD；w121 `bclr r18,31` 若 valid=0 就跳到 w216 去睡）。所以 `prefetch_pd=1` 只表示"历史上检查了奇数次"，**不是**"卡在半路"的标记；真正能证明 thread6 没处理该帧的是 **两个槽的 w0.valid 都还是 1**（fw0 走到 w122 就会清 0）。

### 11.3 T1(wake=6) 的时序与"2 PD / SRAMBYTE=0"的机理

T1 现场（`board-m9w33b2-t1-prewrite-diag.txt`、`-t1-ping-postwrite.txt`、`-t1c-txdiag.txt`、`-t1b-pd-raw.txt`）：
- **wake 前**（4065 s）：`c0 WK=0 PC=0x388 PROF=0x16000`；`q162 PDFIFO=0x901(WR=1 RD=9) HEAD=110372 TAIL=110540 pend=168`；`schedq[1..3]=01010110/01020230/01030310`；`0x2a28=0`；`BBH_TX2` 全 0；`qm SW_RST_CTRL=0 EGRESS_FLUSH=0`。
- **写 `0x82280004=6`（core0 RNR `CFG_CPU_WAKEUP`，偏移 +0x04，`XRDP_AG.h:15726`）**：回读 6（该寄存器**不自清**：c2 的 WK 也一直是 3＝最后一次 stage3 写值；CFE `bcm6856_natc.c:2950-2960` 也是显式写 0 来复位它）。
- **写后**（≈2–3 s 和 4780 s）：`c0 WK=6 PC=0x388 PROF=0x16000`（**THR 仍 5、IDLE=1，未出现 THR=6**）；`q162 HEAD 110372→110380 (+8 = 2 帧)`, `TAIL 110540→110580 (+40)`, `PDFIFO 0x901→0x109`（WR 1→3、RD 3→1，各 +2 帧：2 popped + 2 pushed，环仍满）；`BBH_TX2 SRAMPD=2 SRAMPKT=2 SRAMBYTE=0 LENERR=0 DDRPD=0 ...`（随后 4780 s 读到 0 是**读后清零**）；`ping 0/5`。
- 之后 `HEAD=110380` 冻结、`TAIL→110572`（+192=48 帧）：**thread6 只被唤醒了一轮（2 帧）就再也没动**。

解读：
1. **wake=6 被 RNR 接受并生效**：thread6 跑了至少 2 次迭代（2 个 PD 经 BBH_TX2 送出，SRAMPD=2 可证）。所以 H10-B（"完全没醒"）排除；现象是"**醒一次、做 2 帧、然后永远不再醒/不再取 PD**"（丢唤醒，或醒来后卡在别处）。
2. **"2 帧"为什么正好 2**：qw 0x109 与 0x901 的两个 nibble 表示 WR/RD 各 +2；**可能**就是 `ctx_sleep` 前的一次性处理量或 2 槽满。日志不足以断定，需 E2（连写 3 次 wake=6 看每次是否各 +2）。
3. **SRAMBYTE=0**：见 11.1-2：BBH_TX 只从 `bb_msg`(w0,w2) 拿数据，w1(packet_length) 不在消息里；BBH 的计数显示"2 包、0 字节、无 LENERR/无 drop"→ 极可能**帧长被当作 0 送出**（这也解释 ping 0/5）。这是目前最具体的"为什么 ping 不通"线索。
   - 可立即验证：下一轮坏现场 wake=6 后，立刻读 BBH_TX2 的 0x700 区（SRAMPD/SRAMPKT/SRAMBYTE/DDRPD/DDRPKT/DDRBYTE/LENERR/PDDROP/STSCNT/STSDROP/MSGCNT/MSGDROP/FLUSHPKTS）和 XLMAC0_2_1G 的 TX 统计/线上抓包，看"2 个 0 字节包"还是"2 个 60B 包但 MAC 侧丢了"。
4. **为何 thread1 没接手**：`q161` 的 keepalive 仍正常（每 200 ms 一帧、q161 的 prefetch 在 0x10↔0x30 翻转、BBH_TX1 SRAMPD 持续 +~10/TICK）——说明 thread1(update_fifo)/thread5(LAN1) 与 QM g0 的工作流没死；q162 属于同一 g0（rnr_task=1）但 LAN2 的 thread6 不动 → 问题在 thread6 的唤醒链（BBH_TX2 的 rnr_cfg task=6 或 QM 的 update_fifo 唤醒），不在 QM 组配置/表。

### 11.4 thread6 的唤醒/运行判据 + 只读取证清单 + 单变量实验优先序

**判据（从高到低可靠）**：
- `PROF(0xb0)`：`CURR_THREAD_NUM[17:14]` 是否出现 `6`；`IDLE_NO_ACTIVE_TASK bit13` 是否 0（注意 idle 时看最后跑的线程：好 boot 常态 `0x16000`=THR 5/IDLE 1；T1 全记录都是 0x16000）。
- `PC_STS(0x5c)`：`CURRENT_PC_ADDR[12:0]` = **word 索引**（=byte/4）。thread6 正常执行应在 `tx_task` 代码窗（fw0 word 94..~232 → 0x5e..0xe8 附近）；沉睡在 `ctx_sleep` 处；`0x388` 之类=NOP 区=异常扫（同 Type B 坏 boot 的 0x115 常态/扫）。
- `PDFIFO_PTR(qm+0x6000+q*4)` 的变化：`WR` 增=QM 推了新 PD；`RD` 增=thread6 取了 PD（fw 侧送 BBH 的“应答”）。`HEAD/TAIL`（DQM 0xfb4/0xfb8+q*8）给 pop/push 积压。
- `schedq[q]` 的 prefetch_pd 翻转（**只能作"检查次数奇偶"**，见 11.2 校正）。
- `BBH_TX2` 计数器（`bw 2 0x28..0x3c`，读后清零）→ 是否真有包出、字节数是否 0、哪个 drop 计数动。
- `tx2+0x10/0x18`（`RNRCFG_1/2`，期望 `0x545 / 0x603aa` → task 6；M9 驱动不写这两处，来自 CFE）。

**只读取证清单（下一轮坏现场，按顺序、全部只读）**：

| # | 读什么 | 命令/地址 | 目的 |
|---|---|---|---|
| 1 | BBH_TX2 全 13 计数器（先读=清） | `echo "txdiag 2" > .../bcm6858_rx_state`（或 `bw 2 0x28..0x3c`） | 基线（SRAMPD/DRAMPD/LENERR/PDDROP…） |
| 2 | q162 DQM + QM | 读 `dw`（HEAD/TAIL/ST/TV/DV）、`qw 6000+162*4` | 积压/指针基线 |
| 3 | 槽原字节 | `mw 0 0x40..0x5f`（q162 A/B）、`0x20..0x3f`（q161） | PD 字段（E4 的元素） |
| 4 | `schedq[1..3]`+`0x2a28` | `mw 0 0x1808..0x1818`、`0x2a28` | prefetch 奇偶、TCONT 计数 |
| 5 | 写 `rw 0 0x04 6`（wake=6） | 仅写这一个寄存器 | 触发 thread6 |
| 6 | **写后立刻**（<10 ms、100 ms、1 s）各读一次：`dw` q162、`rw 0 0xb0`、`rw 0 0x5c`、`txdiag 2` | | 是否 THR=6、PC 是否进 tx_task 窗、HEAD 是否前进、SRAMPD/SRAMBYTE/DDRPD 各增多少 |
| 7 | 再写 `rw 0 0x04 6`（2–3 次，间隔 200 ms） | | 每次是否又 +2 PD（区分"每次唤醒都工作" vs "一次后不再响应"） |
| 8 | 写后 `mp_tx 2 1`（发 1 帧）→ 读 `dw` q162、`mw 0 0x40..0x5f` | | 新帧是否被处理 / 槽是否被覆写 |
| 9 | `tx2+0x10/0x18`（`bw 2 0x10`, `bw 2 0x18` 需驱动支持，或确认 txdiag 已读） | | 确认 `RNRCFG_2.task=6` |

**单变量实验（按风险从低到高）**：
- **E1（只读先做）**：上表 1–5 → 6 的时序取证。零写入风险（写 `CPU_WAKEUP` 同一写口已用过 = T1）。
- **E2（极低）**：T1 式 wake=6 连写 3 次（间隔 200 ms），每次后读 `dq`/`txdiag 2`。若每次各 +2 帧 → thread6 每 wake 做 2 帧后睡（**丢唤醒可坐实**）；若只有第一次 +2 → 醒来后卡在别处。
- **E3（低）**：wake=6 后立刻 `echo "mp_tx 2 1"`（驱动已支持）再读 → 看纯新帧能否推进（区分"槽里旧 PD 卡住" vs "thread 死"）。
- **E4（判定 PD 长度字段，关键）**：要一条 **长度 ≠ 60 B** 的 PD 槽样本。最省事：**坏现场**就是天然"停帧标本"——用 `mp_tx` 或让主机发不同长度帧（如 128 B / 1500 B 的 ARP/ICMP），帧会停在槽里不动，读 `mw 0 0x40`：看 `w3[26:18]`、`w1[13:0]`、`w0[15:0]` 随帧长怎么变 → 一次定案"哪个字段是长度"。（若 `mp_tx` 固定 60B，需要 lead 在驱动里加长度参数或发大 ping 后立刻读——退路是用 `txmon` 抓 `TX[skb]` 的 len 与槽快照。）
  - 预期判读：若 `w1[13:0] == 帧长` → 结构体语义（packet_length）对，此前 18 是 q162 特有异常；若 `w3[26:18] == 帧长` 而 w1 恒定 18 → fw0 agg 分支用法对（长度在 payload_offset 位域）；若 `w0[15:0]` 随帧长变 → 需要换布局解释（不太可能）。
- **E5（结论性）**：若 E2 证明丢唤醒，则给它一个"对每次 TX 提交补写 `CPU_WAKEUP=6`"的规避（与 §10 F1 同）；若是"醒后卡在 w118..w122"，则不能再靠唤醒，需查 thread6 的 `CNTXT`（r16/r8..r12）是否被写坏（读 `CNTXT[6*0x80+0x28]`，需 EN=0 才可读）——与 Type B 的 core0 thread1 是同一类问题。

**明确排除**：`prefetch_pd` 本身当"卡死位"（11.2 已校正：它只是每次检查的翻转）；`0x2a28`（fw 运行时 TCONT 字节计数）；QM g0 组配置（T1 前 q161 一直正常、q162 属同一 g0）；`CPU_WAKEUP` 回读值（不自清，仅"最后写入"）。

### 11.5 本轮新增引用

- PD 结构体/字段宏：`CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_data_structures_auto.h:47-157`（`RDD_PROCESSING_TX_DESCRIPTOR_DTS`）、`:187-311`（`SECOND_LEVEL_Q/FIRST_LEVEL_Q/FLAG_1588/COHERENT/HN/PACKET_LENGTH/AGG_PD/ABS/PAYLOAD_OFFSET_OR_ABS_1/BUFFER_NUMBER_0_OR_ABS_0_READ_G`）、`:2719-2801`（`RDD_CPU_TX_DESCRIPTOR_DTS`，ring 版，w0[30:22]=first_level_q、w1[13:0]=packet_length、w3 同 PD 的 w3 布局）；`PON_6858/.../rdd_data_structures_auto.h:276-386`（同构）。
- firmware 侧构造参考：`CFE.../sdkroot/rdp/firmware/spdsvc/xrdp/rdd_spdsvc.c:179-224`；`firmware/cpu/xrdp/rdd_cpu_tx.h:86-118`、`rdd_cpu_tx_ring.c:107-147`（含 `CPU_TX_RING_COPY` 主机写 ring 的字段序列）。
- fw0 读 PD 的指令：`m9-fw0-recon.md` §2.2（w111 ld.w desc → w116/117/118 prefetch 翻转写回 → w119/120 ld.d PD → w121 bclr valid 分支 → w122 清 w0 → w126 `ext r25(r21,9,18,0)` → w136-143 `+((w29_28+1)<<2)` → w151 `ext r25(r19,14,0,0)` → w162 `+4` → w192 `bb_msg r20,r11,r18,cmd=0x01`）。工具 `/tmp/fw0.dis`。
- RNR 寄存器偏移：`CFE-0034-source/sdkroot/rdp/drivers/rdp_subsystem/BCM6858/autogen/XRDP_AG.h:15723-15765`（`GLOBAL_CTRL 0x00, CPU_WAKEUP **0x04**, INT_CTRL 0x08, INT_MASK 0x0c, GEN_CFG 0x30, SCH_CFG 0x4c, BKPT 0x50/0x54/0x58, PC_STS 0x5c, PROFILING_STS 0xb0`）；gen-src `port/xrdp/gen-src/rdp_subsystem/XRDP_AG.h:15723-15765` 相同。**更正 §10.6**：`CPU_WAKEUP` 是 **core+0x04**（不是 +0x2c）；T1 的 `0x82280004` 即为正确地址。
- BBH_TX 计数语义：`port/xrdp/gen-src/rdp_subsystem/XRDP_BBH_TX_AG.c:3082-3135,3340-3480`（SRAMPD/SRAMPKT/SRAMBYTE/DDRPD/DDRPKT/DDRBYTE/LENERR/PDDROP/STSCNT/STSDROP/MSGCNT/MSGDROP/FLUSHPKTS 的字段说明）；实例地址 `XRDP_BBH_TX_ADDRS`（`0x82d00000+0x4000*inst`；TX2=0x82d08000）。
- T1 现场文件：`port/owrt-test/logs/board-m9w33b2-t1-prewrite-diag.txt`、`board-m9w33b2-t1-ping-postwrite.txt`、`board-m9w33b2-t1c-txdiag.txt`、`board-m9w33b2-t1b-pd-raw.txt`、`board-m9w33b2-t1b-mem0-read.txt`（含 q160..q163 槽原字节、schedq[0..7]、BBH_TX2 寄存器）；`board-m9w33b2-t1.log`。
- 驱动：`bcm6858_xrdp_main.c` — `txdiag` 读 BBH_TX 计数区（`0x700..0x73c`）、`m9w33_txmon_sample` 读 schedq/PDFIFO/DQM/PROF/PC 的方式（`m0+0x1800+(q-160)*8` 等）。


## 12. 六期：T1（wake=6）的解读——线程号空间、PROF/PC 语义、PD 字节数来源与定因实验（m9w33b2 第三波）

> 数据来源：lead 消息 m06604（board-log §45 续：3× wake=6 + mp_tx 2 1）；现场文件 `board-m9w33b2-t1*.txt/.log`（§45、§45 附件二）；CFE 头文件 + fw0 反汇编（`/tmp/fw0.dis`，rnr-asm.py clean-room 版）。本轮**只读**；编号引用见 12.7。

### 12.0 结论速览

1. **wake=6 没打错线程**：`IMAGE_0_DS_TM_LAN2_THREAD_NUMBER = 6`（LAN0..LAN6 = 4..10，3 号空号）→ 写 `CPU_WAKEUP=6` 对应 **q162 的 tx_task 线程（thread 6 = DS_TM_LAN2）**。证据不止枚举：每次 kick 后唯一的 q162 发送者（thread 6 → `BB_ID_TX_XLMAC0_2_1G=36` → **BBH_TX2**）计数确实动了（SRAMPD +2/+2/+1、HEAD +8/+8/+4）。
2. **`PROF=0x6000 (IDLE=1, THR=1)` 不是"wake 叫醒了 thread 1"**：`PC_STS=0x424` 是**字节地址 → word 265**，落在 TM 动作代码区（word 178..274，`TM_ACTION_PTR_TABLE[16]=scheduling_update_status` 0x2C8=word 178；`[0]=basic_scheduler_update_dwrr` 0x44C=word 275），是 **tx_task 尾巴经 0x2a00 动作表调用"调度动作"时保存的上下文**。好 boot 的空闲快照完全同型：`THR=5 + PC=0x115`（word 277，在 `basic_scheduler_update_dwrr` 里）。`IDLE_NO_ACTIVE_TASK=1` 表示"无活动任务"，此时 `CURR_THREAD_NUM` 是**当前挂着/最近被换出的线程号**，不是"被唤醒的线程号"；AG 对两字段只有 "Current thread num" 与 "No active task"（`XRDP_RNR_REGS_AG.c:1518-1531,1499-1512`）。要坐实"wake N → thread N"需 12.5 E1（紧循环采样）。**判 `thread 6` 真跑过靠的是 BBH_TX2 计数，不是 THR。**
3. **PD 里 `w1[13:0]=18` 不是 60 B 帧长**；`w1` 是 `PACKET_LENGTH[13:0]`（结构体语义），但好/坏槽都恒为 `0x12`，说明它在这条 `CPU_TX_RING → q162` 路径里**不是帧长**（帧长 60 只以 `w3[26:18]=0x3c` 出现，即 `payload_offset_or_abs_1` 的低 9 位，且 `agg_pd=1`）。**且 fw0 发 BB 消息时根本不发 w1**：`bb_msg r20, r11, r18, b14=1, b13=0, cmd=0x01`（w192）只扛 `w2`(r20) 和 `w0`(r18)。
4. **`SRAMBYTE=0` 是"BBH 收到/发出 0 字节的 PD"的实情，不是读错**：`XRDP_BBH_TX_AG.c:3340-3480` 明说 SRAMPD/SRAMPKT= "packets transmitted from SRAM"、SRAMBYTE="bytes transmitted from SRAM"、DDR*= "from DDR"、LENERR="length error"。T1 里 SRAMPD 增、SRAMBYTE=0、DDR 计数=0、LENERR=0 → BBH_TX2 把 2 个 PD 算成 **2 包 0 字节**（没有"长度错误"）。字节数只能来自 BBH 收到的那对字（w0/w2）或它自己去读的存储；**w1 不在其中**。
5. **与 LAN1 Type B（q161）不是同一处断点**：LAN1 Type B 是 **core0 上下文失控**（IDLE=1 却 PC 横跨 NOP 区扫、THR=1、所有队列都冻、wake 无效）；q162 是 **core0 健康**（THR=5、PC=0x388 在 tx_task 窗内、q161 keepalive 每秒 4 单位照走），只有 q162 的 DQM HEAD 卡住 + PDFIFO 满 + `schedq[2].prefetch_pd=1`。**共同点只有"PDFIFO 满 / prefetch_pd 停奇 / HEAD 不动"这三件套**——它是"QM↔fw0 在**某个队列**上状态机失步"的表面症状；q162 上 thread 6 仍能被外部 kick 推 2 帧。
6. **host 侧能做的只有"踢一下（推 1–2 帧）"与"QM 全局软复位/重建"两类**；没有针对该队列状态机的外科手。**要根治只能换 core0 fw0（PON_6858 新 fw0 + 对应 DS 布局）或整 XRDP 断电重初始化**——且都要 lead 评估值与不值（M9 多口 4/6 冷启好）。详见 12.5。

### 12.1 T1 现场解读（逐条对齐 §45 / §45 续数据）

状态机（坏现场基线，uptime 6952 s）：`q162 PDFIFO=0x109`（WR n=3 / RD n=1，满 2 槽）、`HEAD=110380`、`TAIL=110600`（pend 220）、`schedq[2]=0x01020230`（prefetch_pd=1）、`WK=6`（上次写入残留，非状态）、`PC=0x388`、`PROF=0x16000 (THR=5)`、`BBH_TX2=0`。

| 动作 | 观测 | 解读 |
|---|---|---|
| 基线上 3× `wake 6`（每次写后 ~xx ms 读） | #1：`HEAD 110380→110388`(+8=2 帧)、`PDFIFO 0x109→0x901`（WR 1/RD 9 = 满）、`BBH_TX2 SRAMPD=2 SRAMPKT=2 BYTE=0`、`schedq[1]=0x01010130` 瞬态、`PROF=0x16000`；**#2**：抓到 `PROF=0x6000 THR=1 PC=0x424`、`HEAD→110396`(+8)、`PDFIFO→0x109`、`BBH_TX2 +2 PD`；1.2 s 后回 `THR=5 PC=0x388`；**#3**：`schedq[2] 0x01020230→0x01020210`（prefetch_pd 清 0 且保持）、`HEAD→110400`(+4=1 帧)、`PDFIFO→0x800`、`BBH_TX2 +1 PD` | 每次 kick → thread 6 跑一遍、推 1–2 帧到 BBH_TX2、PDFIFO 在 4 个合法态之间转（0x109→0x901→0x109→0x800），然后**又停在"不再被 QM 弹"的状态**。说明 **(a) thread 6 仍可被外部 kick 唤醒并执行 tx_task**；**(b) 卡点在"QM 不再 pop 这个队列 / 新帧进不来"**，不是 thread 6 死。 |
| `mp_tx 2 1` | sent=1/1 consumed_ok=1、**TAIL +4**（新帧进了 DQM 环）、**HEAD 不动**、`PDFIFO=0x800`、`BBH_TX2=0`、槽内容不变 | 新帧**写进了 DQM 环**但 QM **不 pop**（不产生新的 PD 给 thread 6）→ HEAD 不动。**这就是"收帧正常 / 发送链在 QM 侧断掉"**。 |
| 1 h 后复查（uptime 8036 s） | `q162 PDFIFO=0x901`（满）、`HEAD=110372` **未动**、`TAIL=110504`（pend 132）、`schedq[2]=0x01020210`、`BBH_TX2=0` | 长时间自愈为零：**永久卡在"QM 不 pop"**；`schedq[2].prefetch_pd=0` 时槽选择停在 slot A（0x40），与"PDFIFO 满/RD 不前进"一致。 |
| 好 boot 对照 t4/t5/t6 | q162 `PDFIFO=0x808→0x0`、`HEAD==TAIL` 正常前进、`BBH_TX2=24 PD/2466 B`、`mp_tx` 单帧后 `HEAD/TAIL 同 +4` | 好 boot 每帧都走完"QM pop → fw 处理 → BBH 发"一圈。**同一条路径**在坏 boot 卡在 QM pop。 |

**判据（与 §11 Q3 的三条判据对照）**：
- 判据①（PROF `THR=6`/`IDLE=0`）：**不成立**——只在 #2 抓到 THR=1（不是 6）且 IDLE=1。→ 判据① 不可用（见 12.3）。
- 判据②（PC 落 tx_task）：**不成立**——`0x424` 是调度动作，不是 tx_task；好 boot 也是同一类"动作"PC。
- 判据③（PDFIFO RD 前进 / DQM HEAD 前进）：**成立**（每次 kick HEAD 前进 2/2/1 帧）。

### 12.2 (a) 为什么写 6 却读到 THR=1 / PC=0x424

**线程号枚举（三处一致）**：
- `vendor/broadcom-sdk/rdp/projects/XRDP_CFE/drivers/rdd/rdd_data_structures_auto.h:3156-3178`（`CFE-0034-source` 下同文件同值）：`BUDGET_ALLOCATION=0, UPDATE_FIFO=1, FLUSH=2, LAN0=4, LAN1=5, LAN2=6, LAN3=7, LAN4=8, LAN5=9, LAN6=10`（**3 号空号**）；`PON_6858/.../rdd_data_structures_auto.h:7782-7797` 相同（另加 LAN7=11）。
- `CFE.../projects/XRDP_CFE/drivers/rdd/rdd_runner_tasks_auto.c:38-44` 的 `image_task_names[0]` = {0 BUDGET, 1 UPDATE_FIFO, 2 FLUSH, 3 LAN0, 4 LAN1, 5 LAN2, 6 LAN3, ..., 9 LAN6} —— 这是**"任务名序号"**（LAN0=3），**不是线程号**；LAN0..LAN6 的线程号 = 任务名序号+1（4..10）。**"task 6" ≠ 线程 6**：任务名 6 是 LAN3，线程 6 是 LAN2。lead 的 "task=6" 若指 `THREAD_NUM=6`，对应 **LAN2 = q162** ✓。
- 反证：kick 后得 PD 的是 **BBH_TX2**（不是 TX3）→ 6 确实是 LAN2 的线程号。

**同型对照（证明 PC/THR 是"空闲快照"）**：

| 情形 | PROF | THR | PC_STS | PC/4 (word) | 所在 |
|---|---|---|---|---|---|
| 好 boot 空闲 | 0x16000 | 5 (LAN1) | 0x115 | 277 | `basic_scheduler_update_dwrr`（0x44C=word 275，TM 动作[0]） |
| 坏 boot T1 #2 | 0x6000 | 1 (UPDATE_FIFO) | 0x424 | 265 | TM 动作区（word 178..274 = `scheduling_update_status` 0x2C8=word 178，动作[16]） |
| 坏 boot 平时 | 0x16000 | 5 | 0x388 | 226 | tx_task 主体（`ld.w r15,[r8]` 读 BBH 队列描述符） |
| 好 boot 瞬时 | 0x16000 | 5 | 0x13c/0x274/0x3dc | 79/157/247 | tx_task 各段（读槽/发消息） |

- `PROFILING_STS` 字段：`IDLE_NO_ACTIVE_TASK` bit13，`CURR_THREAD_NUM[17:14]`，`PROFILING_ACTIVE` bit18（`XRDP_RNR_REGS_AG.c:1518-1531`）；`PC_STS` = `CURRENT_PC_ADDR[12:0]` = **指令 word 号**（`XRDP_RNR_REGS_AG.c:1499-1512`；`0x115→word 277` 与好 boot THR=5 对应 t5 已证；`0x424` 解码到 word 265 与 `0x44C/0x2C8` 同区）。
- `IDLE=1` 下的 `THR`/`PC` 是**当前"挂着"的上下文**（无活动任务），不是"最近一次被 CPU_WAKEUP 指定的线程"：AG 对 `CPU_WAKEUP` 只说 "Writing … generates a request towards the runner scheduler" / "THREAD_NUM: the thread number to be invoked by the CPU"（`XRDP_RNR_REGS_AG.c:2205-2235`、`:130-142`）。
- 所以 **"THR=1" ≠ "wake 6 叫醒了 thread 1"**；`THR=1` 是"此刻挂着的上下文是 thread 1（UPDATE_FIFO，管家线程）"。合理链路：wake 6 触发线程调度，thread 6 跑 tx_task 发 2 个 PD，其尾部经 0x2a00 动作表调 `scheduling_update_status`/`basic_scheduler_update_dwrr`，中途线程切换/采样，读到了当时挂着的 thread 1 上下文。**不能**从单次 PROF 断言"wake 6 → thread 1"，也不能断言"wake 6 → thread 6"（需要 E1 紧循环证据）。
- 若想从源码找"为什么线程1 会被调度"：thread 1 = `DS_TM_UPDATE_FIFO`（`update_fifo_read`，resume 0x548=word 338；r10=BB_ID_QM_RNR_GRID|BBH_QUEUE_TABLE、r11=UPDATE_FIFO_TABLE 0x2a40、r12=PD_FIFO_TABLE、r14=COMPLEX_SCHEDULER_TABLE|AGING_VECTOR、r9=SCHEDULING_QUEUE_TABLE|BASIC_SCHEDULER_TABLE，`rdd_init.c:246-256`）；它是 QM `bb_msg`（BB_ID_QM_RNR_GRID=27，`rdd_data_structures_auto.h:3953`）的常驻承接线程，**后台会因 QM 的 update-fifo 事件被唤醒**（与 q161 keepalive 每 200 ms 产生的 update 事件同源），因此"空闲快照看到 thread 1"完全可以是它的常态活动。**"thread 1 = QM 弹栈任务"不准确**：QM 的 pop 是 QM 微码/硬件（DQM 的 HEAD 推进），thread 1 只读 0x2a40 update-fifo 表、改 0x1800 描述/aging，并给 QM 回 `bb_msg`；真正把 PD 发给 BBH 的是 LAN thread（q162 → thread 6）。

### 12.3 (b) PD 长度、DQM 条目与 `SRAMBYTE=0` 的字节数链

**16 B "processing PD" 字段表**（`CFE.../rdd_data_structures_auto.h:47-157` 结构体 + `:187-311` 宏；w = 大端 32-bit 字）：

| word | 位域（MSB→LSB） |
|---|---|
| w0 | [31]valid [30]headroom [29]dont_agg [28]mc_copy [27]reprocess [26]color [25]force_copy [24:16]second_level_q **[15:7]first_level_q** [6]flag_1588 [5]coherent [4:0]hn |
| w1 | [31:22]serial_num [21]priority [20:14]bn_num **[13:0]packet_length** |
| w2 | [31]drop [30]target_mem_1 [29:28]mcst_bcst [27]ingress_cong [26]lan [25:18]ingress_port(union: flow/source_port/lag_port/lan_vport) [17:0]union3(bn1_first \| abs3) |
| w3 | [31]agg_pd [30]target_mem_0 [29]abs **[28:18]payload_offset_or_abs_1**（并集 sop[11]） [17:0]buffer_number_0_or_abs_0（并集 bn0_first[18] / abs0） |

**T1b 槽 A 解码**（`q162 slotA = 80 00 00 3c | 00 00 00 12 | 00 00 00 00 | c8 f0 00 81`）：
- w0=0x8000003c → valid=1, coherent=1, hn=28, `first_level_q=0`, `second_level_q=0`, flag_1588=0；
- w1=0x00000012 → `serial_num=0, priority=0, bn_num=0, **packet_length=18**`；
- w2=0 → lan=0, ingress_port=0, union3=0；
- w3=0xc8f00081 → **agg_pd=1**, target_mem_0=1, **abs=0**, `payload_offset_or_abs_1`=0x23C=572（其低 9 位 = **0x3C=60** 即 lead 看到的 "60"）, `bn0`=0x81=129。
- 好 boot 的 q161 空槽同形（`w1=0x12`、`w3=0xc8f000c5/0xc8f0008a` 一族），**说明这些位组在好/坏里是一样的"残留在槽里的描述符"**；**`w1=18` 不是帧长，`w3[26:18]=60` 才是与 60 B 帧长一致的那个数（在 `payload_offset_or_abs_1` 字段里）**。

**fw0 的读/发改动（`/tmp/fw0.dis`，thread 6 的 tx_task，resume 0x178=word 94）**：
1. w111 `ld.w.alt r14,[r9]` 读 `schedq[q]`（0x1800+q*8）；w116 用 `ins r10,r14,1,29,4` 把 **prefetch_pd** 插到 r10 的位 4（**槽址 = base + prefetch_pd*16**）；w117 `xoris r14,0x20000000`（= 大端 bit29 = 字节0 bit5 = `prefetch_pd`）翻转；w118 写回；w119 `ld.d r18,[r10]`、w120 `ld.d r20,[r10+8]` → **r18/r19 = (w0,w1)、r20/r21 = (w2,w3)**；
2. w121 `bclr r18,31,+95` → **w0.valid==0 就跳走**；w122 `st.w r0,[r10]` **把槽 w0 清 0**（槽被"消费"）；
3. w123 `bclr.2 r21,31,+27` → **w3.bit31 = `agg_pd`** 分支；w126 `ext r25,r21,9,18,0`（取 w3[26:18]，即 `payload_offset_or_abs_1` 低 9 位）；w128 `ext r31,r20,8,0,0`；w129 `ld.b r29,[0x2a95]`（=160）；w130 `adds r23,r23,r29`；w131-134 组 r15（含 `r25`、`r23`、`r20` 的位段）；w135 `ext r14,r21,2,16,0`、w136 `ext r30,r21,2,28,0` + `addis r30,1`；w140 `ld.b r26,[0x1d00+r31]`；
4. **w192 `bb_msg r20, r11, r18, b14=1, b13=0, cmd=0x01`** → 发给 BBH_TX：`r11 = BB_ID_TX_XLMAC0_2_1G(36) | (COMPLEX_SCHEDULER_TABLE<<16)`（`rdd_init.c` 的 LAN2 上下文，r11），**数据只有 r20(=w2) 与 r18(=w0)**；**w1（含 packet_length）没进这条消息**；
5. w147/w161/w240 处还有 `bb_msg r0, r26/r30(=0x1b=27=BB_ID_QM_RNR_GRID), r14, cmd=0x00` → **向 QM 回一条消息**（r14/表项）；w196.. 是 `ctx_sleep 0x178,7` 等睡眠分支。

**BBH 侧计数语义**（`port/xrdp/gen-src/rdp_subsystem/XRDP_BBH_TX_AG.c:3340-3480`，6.18 gen-src 与 CFE `BCM6858/autogen/XRDP_BBH_TX_AG.c` 相同）：
- `SRAMPD/SRAMPKT` = **"packets transmitted from SRAM"**；`SRAMBYTE` = **"bytes transmitted from SRAM"**；`DDRPD/DDRPKT/DDRBYTE` = "from DDR"；`LENERR` = "length error"；
- T1：`SRAMPD=2, SRAMPKT=2, SRAMBYTE=0, DDRPD=0, DDRBYTE=0, LENERR=0, PDDROP=0, STSCNT=...`（群 log）→ **BBH_TX2 认为"传了 2 个 0 字节的包，无长度错误"**。

**"字节数从哪来" 的答案（能证的 + 不能证的）**：
- 能证：**不是 w1**（fw0 w192 不带 w1）；BHH 自己的文档说 SRAMBYTE 是"从 SRAM 发出的字节数" → 这个字节数只能由 BBH 自己对"收到的那 2 个字（w0/w2）+ 它自己再读的存储/队列状态"决定；`agg_pd=1`（w3 bit31）提示这是**聚合/间接 PD**（而 fw0 w123 正对 `w3[31]` 走专门分支）。
- 因此**"w1=18 是 18 字节"的解释不成立**；"帧长 60 藏在 `w3[26:18]`"更可能是 `payload_offset_or_abs_1` 的低位恰为 0x3C=60，或 `agg_pd` 分支把它当 "sop/size" 用——**单凭这几个残槽不能定案**（好/坏槽同形；且好 boot 时 BBH_TX2 的 SRAMBYTE 是正常累加的，说明"发送时"的输入与"残留槽"不一定相同）。
- 不能证：**DQM 条目（q162 环上的 4-单位/帧条目）→ QM 弹栈生成 PD → 写入 q162 两槽 PD FIFO** 这三步在 CFE/gen-src 头文件里**没有公开结构定义**（QM/DQM 是 QM 侧微码状态机；gen-src 的 `XRDP_QM_AG.c` 只有寄存器/表级宏，无"条目字段"说明）——所以我无法给出"哪条指令/字段"的硬引用，只能给可观察事实：`TAIL` 每帧 +4、`HEAD` 每帧 +4、`ST=0x3ff58`、`CFGA=0x00603cc0`（Q_SIZE=0x60=96, START=0x3cc0）、`CFGB=0x80000000`、`TV=44/4008`（tokens total/used）、`DV=42/3774`。
- **结论（对 lead (b) 的回答）**：**`SRAMBYTE=0` 与"PD 长度"无关的字段无关；它是 BBH_TX2 按它收到的那 2 个字把这两条 PD 当成"0 字节包"发出去的计数结果**。要定案哪一位是"BBH 取用的长度"，唯一办法是拿到**发送瞬间**的 (w0,w2) 对与一帧长度已知（60/98/1500 B）的样本（12.5 E4）；如果好 boot 与坏 boot 的**发送瞬间** (w0,w2) 不同（尤其 w3.agg_pd / w3.payload_offset / w2.union3），就能把"0 字节"解释到字段级；如果相同，则"0 字节"是 BBH_TX2 对**本路径**的固有行为（即 SRAMBYTE 不适用于 CPU_TX_RING 路径，本不该拿它当判据）。

### 12.4 与 LAN1 Type B 的对照（是否同一机制）

| 维度 | LAN1 Type B（q161，m9w23–m9w29） | 多口 q162 停摆（m9w28c t2/t3、m9w33b2） |
|---|---|---|
| core0 状态 | **失控**：PROF=0x6000 (THR=1, IDLE=1)、PC 扫 0x1b1..0x1fed 过 NOP 区、IDLE=1 却每 TICK +351 word | **健康**：PROF=0x16000 (THR=5)、PC 在 tx_task 窗 0x388/0x115；q161 keepalive 照常 |
| 受影响队列 | 全部 LAN 队列（q160..q166 都停） | 只 q162；q161/q163 正常（q161 keepalive 每秒 4 单位、q163 无流量） |
| QM 侧症状 | q161 `PDFIFO WR≠RD`（满）、HEAD 不动、NE/POPRDY=2 | q162 `PDFIFO` 满（0x109/0x901）、HEAD 不动、NE=4/PR=4（`ST=0x3ff58`/`0x3ffec`）、**TAIL 照增** |
| `schedq[q]` prefetch_pd | 坏 boot 停 1（0x30/0x130），=1 是"最后一次翻转"的残留 | `schedq[2]=0x01020230`→`0x01020210`；kick 可把它清 0 |
| 外部 wake 效果 | **无效**（写各 task CPU_WAKEUP 都没反应；PC 仍旧乱扫） | **有效但只推 1–2 帧**：3 次 kick → +2/+2/+1 帧、BBH_TX2 +2/+2/+1 PD |
| 机理 | 推测 core0 在初始化/首帧阶段上下文或唤醒状态损坏（fw0 微码/硬件状态机；IDLE=1 而 PC 逃逸自相矛盾） | **QM 侧对 q162 不再 pop**（新帧进 DQM 环 → HEAD 不前进 → 不出新 PD；thread 6 仍能被 kick 运行） |
| 判据 | Type B 判据 = core0 PC 扫描 + 全队列停 | **不成立**；判据改为：q162 HEAD 冻结 / TAIL 前进 / PDFIFO 满 / prefetch_pd 停奇 + core0 正常 |

**判断**：_机制不同、症状重合_。重合的"PDFIFO 满 + HEAD 不动 + prefetch_pd=1"是 **QM↔runner 的 grep **:每个队列都有的 2 槽 PD 环/预取指针状态**；在 Type B 里是 core0 不干活（谁都不 pop、prefetch 不再翻），在 q162 里是 **QM 不 pop 这个队列**（thread 6 仍能干活）。所以：
- **q162 的特有性在 QM/DQM 侧，不在 fw0 的 PD 状态**（`schedq[2]` 的 bbhq=2/sched=2/qbm=1/quantum=1 与 q161 对称，`bbh_tx_queue_id[0]` 0x2a28=0，`basicsched[2]=0x00ff2231`、`bbh_tsched[2]=0x00002231`，无异常）；
- 两处**共享**的只有"PDFIFO/prefetch 是 fw 私有状态、host 写它（0x1808）不回滚"。**不建议**用 LAN1 Type B 的结论（context 恢复/唤醒顺序）直接套 q162——q162 的 core0 好得很。

### 12.5 (c) 定因实验（只读/单变量，按优先级）+ 是否只能换 fw0/reset

**E1（判据① 重建，只读，最优先）**：wake=6 后**不等 1.2 s**，在 ~50 ms 内用紧循环读 `PROF(0xb0)+PC_STS(0x5c)` 20–50 次（驱动可加临时读或 `devmem`），记录 (THR, PC) 序列：
- 若出现 THR=6（或 PC ∈ tx_task 窗 [0x178..0x230]=word 94..140）→ **wake 6 直达 thread 6**（坐实）；若从不出现 THR=6 而只见 THR=1/5 → 说明 CPU_WAKEUP 的"invoke"语义不是"跳到 thread N"，需另找 thread 6 的正常唤醒源（QM 的 cond/update-fifo 事件）。
- 耗时 <1 min，零写风险。
**E2（映射反向验证，只读+一次写）**：在另一坏现场写 `wake 7`（thread7=LAN3）：若 `BBH_TX3`（inst 3，0x82d0c000）的 SRAMPD 增 → 线程号→BBH 实例映射确证；若增在 BBH_TX2 → "线程号空间"假设错。代价：1 次写。
**E3（用 kick 打"窗口"）**：`wake 6` 之后**立即** `mp_tx 2 1`（200 ms 内），再读 `HEAD`：若 HEAD 这次 +4 → kick 打开了"短暂的 pop 窗口"，说明是**QM 对 q162 的调度/令牌（credit）/pop 条件丢失**（不是永久坏）；若仍不动 → QM 对该队列的 pop 状态机彻底卡死（更倾向"需复位"）。
**E4（PD 长度+字节数字段，关键，需一条"发送瞬间"样本）**：好 boot 发一条已知长帧（98/1500 B）后**立刻**读 `mw 0 0x40/0x50`（q162 两槽），并对比 `txmon` 的 `TX[skb] len=`；坏 boot 同样做一次（kick 后立即读）。看：`w1[13:0]` 随帧长变否；`w3[26:18]`/`w3[28:18]` 与帧长关系；`w3.agg_pd` 好/坏是否不同；`w2.union3`（18 位）是否随帧长/地址变。→ 一次定"哪一位是 BBH 取用的长度"，同时判"坏 boot 的 PD 内容与好 boot 有无差"。
**E5（context 检查，只读但需 EN=0）**：`halt` core0（写 `GLOBAL_CTRL=0`，最可能 0x01ffe700→0x01ffe701 的翻位见 §11.5；确认 EN 位）→ 读 thread 6 上下文 `CNTXT[6*0x80 + r*4]`（r16 应为 `0x178<<16`；r8..r12 应为 BBH_QUEUE_TABLE+2*8 / BBH_TX_EGRESS_COUNTER+2*8 / BB_ID_TX_XLMAC0_2_1G|COMPLEX_SCHEDULER_TABLE<<16 / PD_FIFO|BASIC_RATE_LIMITER<<16 / SCHEDULING_QUEUE_TABLE<<16）；与好 boot 对照：
- 若 thread 6 上下文被写坏（r16≠0x178<<16 或 r8..r12 错）→ 与 LAN1 Type B 同源（上下文损坏）；
- 若上下文完好 → 纯 QM 侧问题（thread 6 没病，是没人给它活）。
**E6（QM 侧复位，风险中，需授权）**：只在坏现场、且 E3/E5 之后：`qw 0x04 <bit>` 置 `QM_SW_RST_CTRL` 的 `TM_FIFO_PTR_SW_RST`(bit12)/`CM_RD_PD_FIFO`(bit7) 等（§8.4 的 S1–S4）；或 `qw 0x11c`（`QM_EGRESS_FLUSH_QUEUE`，q162 | FLUSH_EN bit9）——**先在好 boot 验证写后 ping 正常**再用于坏 boot。注意：这些是 QM 全局/组级动作，可能打断 q161/keepalive；且"清零后需重建 0x1800/0x2a40/PDFIFO"的完整初始化可能不在现有驱动里（§8 已列）。
**E7（终极）**：`xrdp_power_reset()` + 全链 `data_path_init`（M8 probe 有现成函数，但 M9 驱动未接）——等价于"重新冷启"，只作"能不能软件恢复"的判据，不是根治。

**是否只能换 fw0/reset —— 结论**：
- 现有证据把 q162 卡点**定位在 QM 侧"不再为 q162 发 pop"**（新帧能进 DQM 环、thread 6 能被 kick 推动、PD 槽内容与好 boot 一致、prefetch_pd 只是结果不是原因）。**host 没有该状态机的"外科复位"寄存器**（QM 只有 global SW_RST / egress flush / TM FIFO ptr reset；`ag_drv_qm_reset_ctrl_set` 无 CFE 调用者，见 §8.3）。因此：
  1. **能软件缓到的极限是"每次 TX 提交后补写 `CPU_WAKEUP=6`"**（§10 F1 / §11）——按 T1 每 kick 推 2 帧，若每条帧提交后都 kick，可能让 q162 "永不进卡死态"或"卡死后被逐帧推动"；但这**只是缓解**（且看 E3 结果是否真能"每帧推"）。
  2. **要根治**：用 **PON_6858 的 core0 fw0（新微码，带修/带 update-fifo 逻辑）+ 对应 DS 布局**，或**整 XRDP 断电重初始化**。但两者都要 lead 评估：多口冷启已是 4/6 好（t2/t3 坏），且新 fw0 与 M8/M9 快照表的兼容性未知（§9/§10 里 CFE vs gen-src 表布局不同）。**在拿到 E1/E3/E5 前，不建议直接上 fw 替换/整断电复位**。

### 12.6 最小复现/取证清单（下一轮上板）

**目标**：①判 wake→thread 链（E1/E2）；②判"kick 后能否带出新帧"（E3）；③判 PD 长度/字节数（E4）；④判 thread6 上下文好否（E5）。
**时刻**：
- 坏 boot 出现后（`q162 HEAD 不动 + pend 增长`）：先 `txdiag 2` 落盘基线（HEAD/TAIL/PDFIFO/TV/DV/ST/CFGA/CFGB、BBH_TX2 全计数、c0 PROF/PC、schedq[1..3]、0x2a28），再逐次做 E1→E3→E4（每次前后各一份 `txdiag`+`mw 0 0x40`/`0x50`）；
- 好 boot 对照（同一镜像、同一物理口）：在发 3 种长度帧（60 ARP/98 ICMP/1500）时，每次 **立即** 读 `mw 0 0x40/0x50` + `txmonlog` 的 `TX[skb] len=`，再 `txdiag 2`。
**要抓的寄存器/计数一页纸**：
- `txdiag 2`（已在驱动）：q161/162/163 PDFIFO_PTR、DQM HEAD/TAIL(+0xfb4/0xfb8+q*8)、SZ(+0x1fb4)/CFGA(+0x1fb8)/CFGB(+0x1fbc)、ST(+0x7b4+q*4)、TV(qm+0x2000+q*8)/DV(qm+0x3000+q*8)、NE(qm+0x70)/PR(qm+0xa0)/FULL(qm+0x40)、QCTX(qm+0x800+q*4)、DQM push/pop(+0x1c/+0x20)、BBH_TX1/2/3 计数、c0/c2 PROF/PC、schedq[1..3]、0x2a28、0x2a40、0x2a64、0x2a94；
- 新增（本轮新发现）：`GLOBAL_CTRL`(0x00) 与 `EN` 位状态（E5 需 halt 读 context 后再恢复）、`CNTXT[6*0x80 + r*4]`（r8..r16）、`QM_SW_RST_CTRL`(qm+0x04) 与 `QM_EGRESS_FLUSH_QUEUE`(qm+0x11c) 的**当前值**（只读即可：确认没有遗留置位/是否被谁设过）、`BBH_TX2`（0x82d08000）全 0x700..0x73c 区（**读后清零**，每次只读一次，避免二次读取得 0 混淆）、`0x2a00..0x2a22`（TM_ACTION_PTR_TABLE 17 项，确认没被改）、`0x1800..0x180e` 三槽 w0/w1。

### 12.7 本轮新增引用

- 线程号枚举：`vendor/broadcom-sdk/rdp/projects/XRDP_CFE/drivers/rdd/rdd_data_structures_auto.h:3156-3178`；`vendor/broadcom-sdk/rdp/projects/PON_6858/drivers/rdd/rdd_data_structures_auto.h:7782-7797`；`CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_data_structures_auto.h`（同值；`rdd_data_structures_auto.h:3160` 起）。
- 任务名表（**task 名序号 ≠ 线程号**）：`CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_runner_tasks_auto.c:38-44`。
- fw0 标签（字节地址）：`CFE.../drivers/rdd/rdd_runner_0_labels.h:4-18`（`update_fifo_read_1st_wakeup_request 0x548`、`tx_task_1st_wakeup_request 0x178`、`flush_task 0x45C`、`scheduling_update_status 0x2C8`、`scheduling_action_not_valid 0x350`、`basic_scheduler_update_dwrr 0x44C`、`debug_routine 0x8C`、`initialization_task 0x18`）。
- `PC_STS`/`PROFILING_STS`/`CPU_WAKEUP` 描述：`CFE.../drivers/rdp_subsystem/BCM6858/autogen/XRDP_RNR_REGS_AG.c:130-142`（THREAD_NUM）、`:1480-1560`（PROFILING_STS 字段）、`:1499-1512`（IDLE）、`:1518-1531`（CURR_THREAD_NUM）、`:2205-2235`（CPU_WAKEUP）。
- Image0 上下文（thread 1/2/4..10 的 r16/r8..r12）：`CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_init.c:190-370`。
- `RDD_PROCESSING_TX_DESCRIPTOR_DTS`：`CFE.../drivers/rdd/rdd_data_structures_auto.h:47-157`；字段宏 `:159-311`；`FIRST_LEVEL_Q` 宏在 `+2, shift 7, 9 bits`（`:191-192`）；`PACKET_LENGTH` 宏 `+6, 0, 14`；`AGG_PD/ABS/PAYLOAD_OFFSET_OR_ABS_1` 宏 `:295-306`。
- fw0 tx_task 指令：`/tmp/fw0.dis`（w111/112/116/117/118/119/120/121/122/123/126/128/129/130/131-134/135/136/140/147/192/196）。
- BBH_TX 计数语义：`port/xrdp/gen-src/rdp_subsystem/XRDP_BBH_TX_AG.c:3340-3480`（及 `CFE.../BCM6858/autogen/XRDP_BBH_TX_AG.c` 同段）；实例基址 `0x82d00000+0x4000*inst`。
- `BB_ID_QM_RNR_GRID=27` / `BB_ID_TX_XLMAC0_2_1G=36` / `BB_ID_RNR0..15 = 0..15`：`vendor/broadcom-sdk/rdp/projects/XRDP_CFE/drivers/rdd/rdd_data_structures_auto.h:3926-3957`。
- T1 现场文件：`port/owrt-test/logs/board-m9w33b2-exp-*.txt`（基线 + 3× wake + mp_tx；由 lead 摘录于 m06604）；`board-m9w33b2-t1b-pd-raw.txt`、`board-m9w33b2-t1b-mem0-read.txt`（槽原字节、schedq、0x2a28）。
- 文档：`docs/plans/M9-stage3-board-log.md:702-760`（§45 及附件）；`docs/plans/m9-fw0-recon.md` §2.3（fw0 读 PD 链，本轮 w119/w120 双 `ld.d` 与 w192 只带 w0/w2 的结论与该节一致并细化）。

---

## 13 三期：E1–E3 实测（坏现场 8100 s）与最终收口

> 本轮（m06695 / §45 续二）只有**只读日志**（`port/owrt-test/logs/board-m9w33b2-exp2-{e1-pre,e1,e2,e3}.txt`，坏现场 uptime 7934–8110 s）+ lead 摘录的 E1–E3 结果，无新寄存器写。E1–E3 是 §12.6 的 E1/E2/E3，但原 E3 的次序被拆开单做了。

### 13.0 TL;DR

1. **E1/E2 的 "`THR=6/7` + PC 扫 NOP" 不能证明 thread 6/7 执行了 tx_task**。好 boot（t2–t6 五份）在 1.30–4.54 s 一样报 `THR=6, IDLE=1, PC=0xf32→0x10cd→0x1fcf`（~527 word/s）；7.1 s 后变恒定 `PC=0x115 THR=5`。E1 的 `PC 0x125→0x6ef`（+0x4e/样本 ≈ 511 word/s）与它**同型**，且**不在 tx_task 代码窗内**。
2. PC 单位更正：`PC_STS[12:0]` = **指令 word 编号**（不是 byte）。§12.1 表里把 `0x388` 当作 byte→word 226（"tx_task 主体"）是错的：`0x388` = word **904**（代码只到 word 499 → NOP 区）；且 `0x1b7`=word 439 正是**健康 core2** 常驻值（fw2 代码止于 word 408，也在 NOP 后）。**PC 在正常核上也落在 NOP 区、也可缓慢"走"**。
3. **E1/E2/E3 的结论是"`wake 6` 已不再有副作用"**：HEAD 110400 不动、PDFIFO 0x800 不变、BBH_TX2 全 0；E3 新帧推入（TAIL +4、push +1）也不弹。对比 T1（同一现场早期）：三次 `wake 6` 各弹 2/2/1 帧、BBH_TX2 SRAMPD 2/2/1。
4. 综合 §8–§13：**卡点在 QM→(缺 pop)＋(缺唤醒) 的链条，不是 thread 6 死**（T1 证明它能被 kick 跑一轮，一次一轮≈PDFIFO 2 槽）；但 T1#3 之后连这一轮也不出现，故坏现场已进入"host 现有寄存器面无法恢复"的层级（详见 §13.4/§13.5）。
5. 收口建议见 §13.5：**默认多口降回单口（`lan_ports=0x2`）；watchdog 只能做"检测+重启"，不要假称能软件复位 q162**；多口 q162 楔死率样本仅 6 冷启（2 坏），不能当统计结论但足够定"实验特性"。

### 13.1 E1–E3 实测（坏现场，uptime 7934–8110 s）

坏现场基线（e1-pre，7934 s；同时刻 lead ping 5 = 0/5）：

| 项 | 值 |
|---|---|
| q162 DQM | `HEAD=110400  TAIL=110612  pend=212  SZ=0x400003 CFGA=0x603cc0 CFGB=0x80000000  ST=0x3ff2c  TV=54/5520 DV=52/5172 NE=4 PR=4 FULL=0 QCTX=0  push=114139 pop=114087` |
| q162 PDFIFO_PTR | `0x800`（WR nibble 0 / RD nibble 8 → 按 2-bit 计数器解 Write=0, Read=2 = **满**） |
| q162 schedq | `0x01020210`（**prefetch_pd=0**，byte0=0x10） |
| q161 schedq | `0x01010130`（prefetch_pd=1，工作正常：q161-old PDFIFO 0x808，HEAD=TAIL=127568，tx_att 31713，ka_sent 31642） |
| q163 schedq | `0x01030310`（prefetch_pd=0） |
| 0x2a28 / 0x2a40..4c / 0x2a80 | 0 / 0 / 0 |
| QM | `SW_RST_CTRL=0  EGRESS_FLUSH_QUEUE=0` |
| RNR core0 | `WK=6  PC=0x388  PROF=0x16000`（THR=5 IDLE=1） |
| RNR core2 | `WK=3  PC=0x1de  PROF=0xe000`（THR=3 IDLE=1） |
| BBH_TX | TX1 `SRAMPD=3330 SRAMBYTE=199800`；**TX2/TX3 全 0** |
| BBH_RX | RX0/1/2 `BBCFG=0x301216 ENABLE=3 SBPMCFG=0x8f`；RX3 `BBCFG=0x301215` |

**E1（`wake 0 6`，was 6→6）**：`M9Z5 WR wake c0 task=6 (was 0x00000006 -> 0x00000006)`；随后 20 次紧读 `0x8228005c`(PC_STS)/`0x822800b0`(PROF)（每次 ~145 ms）：

- `PROF` 20/20 = `0x0001a000`（`IDLE=1, THR=6, ACT=0`）。
- `PC` = `0x125,0x173,0x1c1,0x20f,0x25d,0x2ab,0x2f9,0x347,0x395,0x3e3,0x431,0x47f,0x4cd,0x51b,0x569,0x5b7,0x605,0x653,0x6a1,0x6ef` —— **等差 +0x4e（78 word）/样本**，20 样本 1482 word / ~2.9 s ≈ **511 word/s**。
- ~2.9 s 后：`c0 PC=0x388 PROF=0x16000`（回到 THR=5、IDLE=1、PC 0x388=word 904），`WK=6` 残留。
- 状态（7951 s）：q162 `PDFIFO=0x800 HEAD=110400(未动) TAIL=110616(+4) pend=216 ST=0x3ff28 TV=55/5694 DV=53/5346 push=114206 pop=114153`；`schedq[1..3]=01010130/01020210/01030310`；BBH_TX2/3 全 0；q161-old PDFIFO 0x909 HEAD=TAIL=127828（**q161/keepalive 照常**）。
- 注：`push/pop` 的 +67/+66、`TV/DV` +1、`q161 HEAD +260` 全来自 q161 keepalive（同期 65 帧），**与 q162 无关**。

**E2（`wake 0 7`，was 6→7）**：`wr wake c0 task=7 (was 6 -> 7)`；5 样本 `PC = 0x128,0x176,0x1c4,0x212,0x260`（同 +0x4e），`PROF` 全 `0x0001e000`（THR=7；地址 LSB 说明 7 号线程确实写进 CURRENT_THREAD）。~1.2 s 后回 `PC=0x115 PROF=0x16000`；`0x82181518`（q163 DQM hd/tl）=0/0 不变；BBH_TX3 全 0；无 panic。

**E3（`wake 0 6`，was 7→6，然后立即 `mp_tx 2 1`）**：`m9w27 mp_tx start: lport=2 tx_inst=2 first_q=162 count=1` → `m9y TX[mptx] len=60 slot=0 consumed=1 next=1 woken=0 skip=0 att=1 ser=2` → `mp_tx done: sent=1/1 consumed_ok=1 last_rc=0 DQM push=114859(+1) pop=114805(+0) HEAD=130440/110400/0 TAIL=130440/110620/0 PDFPTR=00000909/00000800/00000000`；BBH_TX2 delta 全 0。之后：q162 `HEAD=110400` 不动，`TAIL 110620`，`PDFIFO=0x800`，`schedq[1..3]=01010130/01020210/01030310`，`c0 PC=0x388 PROF=0x16000`，`q162 hd/tl=0x1af40/0x1b01c`。`woken=0` = `hw_tx_port` 不主动 kick core0。

**与 T1 的对照（同一现场，~7000–7050 s，见 §12 表）**：

| | T1 基线 | T1#1 | T1#2 | T1#3 | E1（8100 s） |
|---|---|---|---|---|---|
| HEAD | 110380 | 110388 | 110396 | 110400 | 110400（**静止**） |
| PDFIFO | 0x109 | 0x901 | 0x109 | 0x800 | 0x800 |
| schedq[2] | 0x30 | — | — | **0x10** | 0x10 |
| BBH_TX2 SRAMPD | — | 2 | 2 | 1 | 0 |
| PROF 采样 | 0x16000 | 0x16000 | **0x6000(T1, PC 0x424)** | 0x16000 | **0x1a000(T6) 全程** |

- T1 的三次 kick 各有 2/2/1 帧副作用（"一次 kick → thread 6 跑一轮 tx_task → 发走 PDFIFO 里现有的 ≤2 个 PD → QM 再补 2 帧进 PDFIFO"）；T1#3 后 `prefetch_pd` 由 1 变 0 并保持，HEAD 由 110396 → 110400 后再没动（7000 s → 8100 s，**>1000 s 冻结**）。
- E1 23 分钟后再 kick：**零副作用**（HEAD/PDFIFO/SRAMPD/push-pop 全不变），只是 `PROF` 变成 THR=6，PC 走 NOP 2.9 s。

### 13.2 好 boot 对照与 PC 单位更正（关键）

**好 boot（`board-m9w28c-t2..t6.log`，t2/t3 坏、t4/t5/t6 好）boot 段（五份完全相同）**：

| 时刻 | core0 | 说明 |
|---|---|---|
| 1.296 s | `PC=0xf32 PROF=0x1a000 IDLE=1 THR=6 ACT=0` | 代码末 word 499(=0x1f3) 之后 = **NOP 区** |
| 2.078 s | `PC=0x10cd`（`Stage3 RNR core0 GLOBAL_CTRL=0x01ffe701 EN=1`） | 0xf32→0x10cd = 411 word / 0.78 s ≈ **527 word/s** |
| 4.54 s | `PC=0x1fcf PROF=0x1a000` | 0x10cd→0x1fcf = 3842 word / 2.46 s ≈ 1562 word/s |
| 7.1 s 起 | `PC=0x115`（每 2.16 s TICK，t2 39×、t3 37×、t4 36× …） | 稳态 |

- 同期 core1：`PC=0x3be PROF=0x6000 THR=1`（1.3 s）→ 之后 `0x1520b48`（PC 低 13 位 0xb48）；core2：`PC=0x27a PROF=0xe000 THR=3`（1.3 s）→ 稳态 `PC=0x1b7`、`WK=3`。
- **好 boot 的 core0 早期就是 `THR=6 + IDLE=1 + PC 在 NOP 区走`**（速率 500–1500 word/s 与 E1 的 511 word/s 同量级）；**健康 core2 稳态 PC=0x1b7=word 439，而 CFE fw2 代码止于 word 408 → 健康核也在 NOP 区**。

**PC 单位（更正 §12.1 表）**：`PC_STS[12:0]` = **word 编号**：
- 出现奇数值（`0x115`、`0x1b1`、`0x1fed`、`0x387`…）→ 不可能是 4-byte 对齐的 byte 地址；
- 13 bit 场覆盖 0..8191：按 word 解恰= fw0 的 8192 word 指令空间，坏 boot 的扫圈在 `0x2000` 回绕也恰= 8192 word；按 byte 解只够 8 KiB（全镜像的 1/4）。
- 于是：`0x115`=word 277（代码区，`basic_scheduler_update_dwrr` 区 w275–277：`ld.h.alt / subs / st.h.alt`，不在任何 `ctx_sleep` 上）；`0x388`=word **904**（NOP）；`0x424`=word 1060（NOP）；`0x13c`=word 316（代码区，update_fifo_read flush 路径 w264–316 区）；`0x274`=word 628（NOP）；`0x3dc`=988（NOP）；`0x3b`=59（代码区）。
- **tx_task 代码窗 = word 94..≈240（= hex 0x5e..0xf0，byte 0x178..0x3c0）**——不是 `[0x94,0x230]`（那是把十进制 230 写成了十六进制）。E1 的 PC（word 293..1775）**一个也不在 tx_task 窗内**。
- 结论：`PC_STS` 在 `IDLE=1` 时不是"正在执行的 PC"（好 boot 早期、健康 core2 都证明它可落在代码之外/线性移动）；**不能拿 PC/THR 判"thread 6 跑没跑"**，只能用副作用（HEAD/PDFIFO/SRAMPD/bb_msg 结果）判。

### 13.3 (a) 回应"thread6 2.9 s / PC 0x125→0x6ef 在做什么？为何不弹 DQM？"

1. **"在做什么"**：不是 tx_task 主循环，也不是某个"等待循环"——PC 是**等差线性扫**（+78 word/样本 ≈ 511 word/s，从 word 293 走到 1775 再回 0x388），跨过代码末 word 499 一直走 NOP；且**期间无任何 tx_task 应有的外部副作用**（无 DQM pop、无 BBH_TX2 计、PDFIFO 不变）。从读数上看就是"CPU_WAKEUP 把 CUR_THREAD 挪到了 6、随后取指指针空走，直到 ~2.9 s 后回到 THR=5/PC=0x388"。好 boot 开局 1.3–4.5 s 也出现同类（THR=6、PC 在 NOP 区走），只是它 7.1 s 后落到 0x115 稳态。→ **"THR=6"≠"thread 6 在跑"**，这条判据（§12.6 E1）的预期被否证。
   - 唯一能确证"thread 6 真跑过 tx_task"的旁证仍是 T1 三次 kick 的副作用（HEAD +8/+8/+4、SRAMPD 2/2/1）。T1 时 E1 的 20 样本读法还没做，所以当时没看到 THR=6 序列；T1#2 抓到的是 `THR=1 PC=0x424`（另一个快照）。
2. **"为何不弹 DQM"** —— 不是线程号问题（6 就是 LAN2；thread 1 是 update_fifo 常驻线程，有 QM `bb_msg` 事件时才会忙，与"有没有 PDFIFO 空间"无直接关系）；**在 T1#3 之后，"wake 6"连 tx_task 都不再跑（或跑而立即无副作用）**，所以没有 pop。
   - 三条并列观测指同一方向：**(i) 新帧还能进 DQM**（E3 `mp_tx`: push+1、TAIL+4）；**(ii) 没有 host 写能重开 q162 的 pop**（§8/§12 枚举：QM 只有 global SW_RST/EGRESS_FLUSH/TM_FIFO_PTR_RST；无"队列级 pop 门铃/阈值"；PDFIFO_PTR 只读）；**(iii) 连 wake 6 的副作用也没了**（E1/E2/E3）。
   - **新发现（tx_task 入口门槛，fw0 word 96–104）**：
     ```
     w96  ld.w   r13,[r8]            ; r13 = BBH_QUEUE_TABLE[i]（4B：b0 prio/mirror, b1 sched, b2 bb_dest, b3 ingress_counter）
     w98  ld.b.alt r14,[r12]         ; r14 = BBH_TX_EGRESS_COUNTER_TABLE[i].counter（byte0）
     w99  ext    r21,r13,8,0,0       ; r21 = byte3 = ingress_counter
     w100 subs   r14,r21,r14         ; ingress − egress
     w101 ext    r14,r14,7,0,0       ; & 0x7f（7-bit 环绕计数）
     w102 subis  r14,r14,8           ; − 8
     w103 bpl    0x334 (word 205)    ; (diff−8) ≥ 0 → w205: bb_msg r0,r11,r0 cmd=0x02 ; ctx_sleep 0x178
     w104 jmp    0x3b0 (word 236)    ; diff < 8 → 另一路
     ```
     即 **tx_task 进门先判 `(BBH_QUEUE_TABLE[bhq].ingress_counter − BBH_TX_EGRESS_COUNTER_TABLE[bhq].counter) & 0x7f ≥ 8`**（表址：`BBH_QUEUE_TABLE=0x2c00`（4 B/项）、`BBH_TX_EGRESS_COUNTER_TABLE=0x1d40`（8 B/项）：`0x2c00+4*i` / `0x1d40+8*i`，i=bbh 队列号；寄存器里 `r12/r8` 由 CFE `rdd_init.c:226-283` 按 LAN 线程给出）。**这段不经过 QM/PDFIFO**：它是 fw0↔BBH_TX 的"积压≥8 才做某动作"闸门。若 T1#3 后该差落到 <8，kick 就不再产生 SRAMPD 也是自洽的——**但这只是候选解释，没有计数器证据**。
   - 顺带：`BBH_QUEUE_DESCRIPTOR` 的字段文档还给出 `ingress_counter`(byte3) = 进 BBH 队列的 PD 数、`counter`(egress, byte0 of egress table) = 出 BBH 的 PD 数；w114 `ins r13,r15,8,0,0` + w115 `st.w r13,[r8]` 是 fw0 回写 descriptor（更新 ingress_counter）；w117 才翻 prefetch_pd。说明**该计数器对是 fw0 维护的队列占用计数**（有 "ceil 到 8" 的 batching 迹象——CFE/gen-src 的 `bbh_tx` / `rdd_bbh_tx` 未见 8 这个常数）。
3. **另一处对照**：`wake 7`（E2）也是"THR=7+PC 走" 但 q163 完全无 DQM/BBH_TX3 反应——与 E1 同型，再次说明"THR=N+PC"不构成"N 号线程跑了"。

### 13.4 (b) 根因边界：core0 fw0 侧 or QM 侧？host 还能做什么？

**能确认的**：坏现场 q162 的 DQM/pop 侧已被 QM 冻结（HEAD 110400 至 8100 s 未动；E3 新帧 push+1 也不弹）；host 在 §8/§12 已枚举的全部 QM/DQM 寄存器里**没有**"队列级 pop 门铃/阈值"；QM 可写面只有：组配置（RNR_CFG/QCFG/PDFIFO/UPDATE_FIFO_CONFIG）、`QM_ENABLE_CTRL`、`QM_SW_RST_CTRL`（bits0..13, self-clear）、`QM_EGRESS_FLUSH_QUEUE`、q-ctx、aggregation/token 初值；`PDFIFO_PTR`/`UPDATE_FIFO_PTR` 只读。DQM 侧只有 CFGA/CFGB/start/size 与（读后清零的）状态计数；`DQM_CFGB` 写 0/1 试过（M8 的 skip_ubus 对照组与 §30 的 q161 试验）无救回记录。

**尚不能完全排除 core0 fw0 侧**（thread6 上下文坏了）：T1 的 kick 有副作用 → 在那时刻上下文是好的；T1#3 后到 E1 之间没有任何对 core0 的写（E1 前 7934 s 收的 e1-pre 与 T1 #3 后 7052 s 的 c0 `WK=6 PC=0x388 PROF=0x16000` 完全一致）→ 上下文状态应没变（除非时间本身有影响）。**缺的判据是 E5**（halt EN=0 读 `CNTXT[6*0x80+r*4]`，对照 CFE 期望 r16=0x178<<16、r8=0x2c08|basic_sched<<16、r12=0x1d50<<16、r9=0x1800<<16、r10=0x0000|…、r11=0x24|complex<<16；见 §13.6 给出的字节偏移）；以及 **BBH 计数差**（0x2c08 byte3 与 0x1d50 byte0）。

**"只能换 fw0 或复位"** —— my judgement：
- 若 E5 显示 thread 6 上下文完好 & BBH 计数差 ≥8 → 卡点在 **QM 侧状态机**（host 不可外科恢复；只剩 `QM_SW_RST_CTRL`（global bits）/`EGRESS_FLUSH`/`xrdp_power_reset()+data_path_init` 三把大锤，且均未在多口坏现场验证；§30 已知 `qm 0x04 bit12` 会杀 RX）→ **只能复位类恢复**，换 fw0 收益低。
- 若 E5 显示上下文坏（或 BBH 计数差 <8 且差值可写）→ 那么是 **core0 fw0 侧**；可试：写回 thread6 上下文（EN=0 时写 CNTXT，再 EN=1）——比换 fw0 便宜，且重启后可复用。
- 无论哪种：**现在证据不足以支持"换 fw0"作为下一步**（多口 q162 楔死后连 wake 都无效，`T1` 的"逐帧 kick"缓解只在楔死早期有效，过了 T1#3 即失效）。

### 13.5 (c) 最终收口建议

1. **默认 `lan_ports=0x2`（单口 LAN1/eth0 或 LAN1）**。依据：多口实验 6 冷启 4 好 2 坏（m9w28c t2/t3，坏在 q162）~33%（CI 宽，勿当精确率），而单口累计 46/47 好（lead 数据）且多口是本轮新增代码（587f1bc0 起）；多口 bug 定位未闭环、恢复手段未验证。多口留作显式参数+告警，不阻塞其他测试。
2. **watchdog：可以，但只当"看门狗+整机重启"用，不要声称能软件复位 q162**。最小判据：`bcm6858` 周期读 `q162 HEAD`（0x18004c+0xfb4+162*8）/`TAIL`（+0xfb8）或 `ka`/ping: 若 "若 5 s 内 TX consumed≥1 但 HEAD 不变且 pend>16" → 计一次；持续 3 次 → 记日志（`txdiag 2` + 0x2c08/0x1d50 + PROF/PC）然后**复位整机**（GPIO/PMB 或 reboot）。**不要**写 `qm 0x04` 的 bit9..12（§30 已知杀 RX）或在生产上写 `wake core 6`（仅早期可能有效且写 CPU_WAKEUP 在 core2 上有副作用风险）。
3. **下一次（若还做）只做 3 件只读/一次写**：① `mw 0 0x2c08` 与 `mw 0 0x1d50`（BBH 计数差，判"门槛"）；② E5（halt 读 CNTXT[6*0x80+r*4] 的 r8/r9/r10/r11/r12/r16，需一次 GLOBAL_CTRL 写回 EN=1；风险低，好 boot 先做）；③ 在**坏现场**试 `qw 0x04 0x1000`（bit12 `TM_FIFO_PTR_SW_RST`；先在同款**好**boot 上验证 ping/RX 存活，且必须知道 §30 的历史损伤）→ 若一次 reset 后 q162 活，则属"QM 状态坏、可复位救"。
4. **一句话**：多口 q162 停摆与 LAN1 q161 Type B 共享"PDFIFO 满(差 8)/prefetch_pd 停翻/HEAD 不动"三症状，但 q162 版 core0 上下文与 q161 工作正常、t1 早期还能被 kick 推帧；到 8100 s 时 wake 失效、只剩 QM 侧无解（host 无外科寄存器）→ 默认回单口、多口降级为实验，watchdog 只做检测+整机重启。

### 13.6 修正与新增引用

- **§12.1 表更正**：`PC_STS` = **word 号**；`0x388`=word 904（NOP 区，不是 tx_task 主体 226）；`0x424`=word 1060（NOP）；`0x13c`=word 316（代码区）；`0x3dc`=word 988（NOP）。tx_task 代码窗 = word 94..≈240（hex 0x5e..0xf0）。原 "PC/4 (word)" 一列混用了两种单位，以本节为准。
- `XTDP_*` 等保留；`TX_STS` 不涉。
- **新引用**：
  - 好 boot PROF/PC 轨迹：`port/owrt-test/logs/board-m9w28c-t2.log` … `-t6.log` 的 1.296 s / 2.078 s / 4.54 s 行（`Stage2 … RNR16 q0c0 … PC=0xf32 PROF=0x0001a000 IDLE=1 THR=6 ACT=0`；`Stage3 RNR core0: GLOBAL_CTRL=0x01ffe701 EN=1 PC=0x000010cd`；`RXPROBE[pre] RNR core0 … PC=0x00001fcf PROF=0x0001a000`）。
  - E1–E3 原始日志：`port/owrt-test/logs/board-m9w33b2-exp2-e1-pre.txt`、`-e1.txt`、`-e2.txt`、`-e3.txt`（本文件 §13.1 的数字全部可在其中 grep）；`/proc/bcmro` 读 `0x8228005c`/`0x822800b0`（xrdp 基址 0x82200000 + RNR_REGS 0x80000 + 0x5c/0xb0）。
  - tx_task 入口门槛：`/tmp/fw0.dis` 0x017c–0x01a4（word 95..105）；`RDD_BBH_QUEUE_DESCRIPTOR_DTS` 定义 `CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_data_structures_auto.h:1412-1459`（byte3=INGRESS_COUNTER，byte2=BB_DESTINATION，+2 字节偏移）；`RDD_BBH_TX_EGRESS_COUNTER_ENTRY_DTS` 同文件 `:587-607`（byte0=COUNTER, 8 B/项）；表地址 `rdd_data_structures_auto.c:76-81`（egress `0x1d40`）、`:274-279`（queue `0x2c00`）；LAN 线程给的 `r8/r12` 偏移 `rdd_init.c:226-283`；`rdd_bbh_queue_init()` `rdd_scheduling.c:44-92`（只在 init 写 bb_destination，不写 ingress_counter）。
  - `PC_STS` 字段：`CFE-0034-source/sdkroot/rdp/drivers/rdp_subsystem/BCM6858/autogen/XRDP_AG.h:3733-3751`（`CURRENT_PC_ADDR` 宽 13，shift 0；`PC_RET` 宽 13，shift 16）；字段描述 `.../autogen/rnr/XRDP_RNR_REGS_AG.c:1404-1412`（"Current program counter address"；无单位说明）。
  - `bcm6858_m9w33_txdiag` 源码行：`work/m9-build/owrt-crysister/build_dir/target-aarch64_cortex-a53_musl/linux-bcmbca_generic/linux-6.18.64/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_xrdp_main.c:4206-4290`（`c0[WK PC PROF]` 读 `RNR_REG_PC_STS`；q162 `HEAD=0xfb4+162*8`、`TAIL=0xfb8+162*8`、`PDFIFO_PTR=0x6000+162*4`）。
  - 单口/多口成功率来源：lead m06695 / m05271 摘录（单口 LAN1 46/47 好；m9w28c 多口 6 冷启 4 好 2 坏 `board-m9w28c-t2.log`/`-t3.log`，坏在 q162）。

---

## 14. m9w34 只读门控表取样：门槛方向、ingress/egress 语义、最终收口

> 数据：板志 §46、`port/owrt-test/logs/board-m9w34-tables-summary.txt`、`board-m9w34-t{1..4}.log`（t1/t2 坏，t3/t4 好；线在 LAN3/lport2/q162）。本节回答 lead 的 3 个问题并给收口判定。

### 14.1 回答 Q1：门槛方向是 **<8 处理 / ≥8 退避**；ingress 计数是"已交给 BBH_TX 队列的 PD 数"

**指令级**（`/tmp/fw0.dis` 0x0178–0x01a0，word 94–104；`rnr-asm.py:86-98` `BR06_TO_MNEM` + `:310-319` 分支编码）：

```
0x0178 [ 94] movi  r22,0xffff
0x017c [ 95] movi.hi.z r17,0x0001
0x0180 [ 96] ld.w  r13,[r8]        ; r8 低16=0x2c08+i*4 → BBH_QUEUE_TABLE[i]
0x0184 [ 97] ins   r8,r13,5,17,20  ; r8 高16 ← basic scheduler 表项地址（scheduler_index）
0x0188 [ 98] ld.b.alt r14,[r12]    ; r12=0x1d40+i*8 → BBH_TX_EGRESS_COUNTER[i] byte0
0x018c [ 99] ext   r21,r13,8,0,0   ; r21 = BBH_QUEUE_DESC[7:0] = ingress_counter 字节
0x0190 [100] subs  r14,r21,r14     ; diff = ingress − egress
0x0194 [101] ext   r14,r14,7,0,0   ; diff &= 0x7f
0x0198 [102] subis r14,r14,0x8     ; flags = (diff − 8)
0x019c [103] bpl   0x0334          ; diff ≥ 8 → 0x334: bb_msg cmd=0x02 → ctx_sleep 0x178,7
0x01a0 [104] jmp   0x03b0          ; diff < 8 → 处理路径（basic scheduler DWRR 0x3b0 → 回 0x1ac 取 PD 发送）
```

- **`diff ≥ 8` → 退避**：`bb_msg r0, r11, r0, b14=0,b13=0,cmd=0x02`（收件人 r11 = `BB_ID_TX_XLMAC0_2_1G | COMPLEX_SCHEDULER_TABLE<<16`）后 `ctx_sleep 0x178,7`（w205/w206）。
- **`diff < 8` → 处理**：`jmp 0x3b0`（w104，delay slot w105 `movi r14,0x1ac` 为返回地址）→ basic scheduler/DWRR 更新 → 0x1ac（w107 `bset r28,5,+102`；r28 由 DWRR 块 w270 `movi r28,0x20` 置位 → 若置位则睡 0x344）→ 0x1c4 递增 ingress、翻 prefetch_pd、读 PD、`bb_msg cmd=0x01` 发送、`cbnz r27,0x17c` 循环 → `ctx_sleep 0x178,7`。

**计数语义（关键澄清）**：

| 字段 | 谁写 | 含义 |
|---|---|---|
| `BBH_QUEUE_TABLE[i].ingress_counter`（0x2c00+i*4 的 byte3，BE word bits[7:0]） | **仅 fw0 tx_task**：w113-115 `addis r15,r21,1; ins r13,r15,8,0,0; st.w r13,[r8]`（每条 PD 发送前 +1） | **已由 runner 交给 BBH_TX[i] 队列的 PD 数**（TX 上行计数，不是 DQM 条目、不是 PDFIFO 条目） |
| `BBH_TX_EGRESS_COUNTER[i].counter`（0x1d40+i*8 的 byte0） | **BBH_TX 硬件** | BBH_TX[i] **已发射**的 PD 数 |
| `diff = (ingress − egress) & 0x7f` | — | **在 BBH_TX[i] 队列里"已收未发"的在途 PD 数** |

- 佐证：好 boot t3/t4：S1 ingress=20 / egress=20（diff 0，PDFIFO=0x000、HEAD=TAIL、pend 0）；S2 21/21（diff 0，PDFIFO=0x101）。坏 boot t1/t2：S1/S2/S3 ingress=239 / egress=238 → **diff=1**（1 个 PD 已交给 BBH_TX2 却从未发射；egress 从 58 s 到 109 s 冻结在 238）。q161 对照：好坏 boot diff 均在 0–1 波动且发包正常 → 说明 diff 0→1 本身不致命。
- **结论（Q1）**：
  1. 门槛是 **<8 处理 / ≥8 退避**。坏 boot diff=1（S4 后 3）均 <8 → **tx_task 不会退避、也不存在"因门槛而跳过"**；它只要被唤醒就会走 0x3b0 处理路径。
  2. ingress_counter **不是**"已进 PDFIFO/已弹"的计数，`diff` 与 DQM 积压（pend 96）**无关**。坏 boot 的 pend 96 是"QM 因 PDFIFO 满（WR−RD=2 槽）而停止从 DQM 弹栈"的结果（HEAD 冻结是果不是因）。
  3. "真正缺的是 QM 的 DQM→PDFIFO pop"**不成立**：QM 侧仍工作（见 14.2：kick 后 QM 立刻补满 PDFIFO、HEAD +8）。真正缺的是 **runner thread6 的后续唤醒** + **BBH_TX2 对已交 PD 不发射**（egress 不动）。

### 14.2 回答 Q2：S4 的 `wake 0 6` 推进的是 "runner 取 PDFIFO + 发 PD + QM 补 PDFIFO" 这一环；卡点在 BBH_TX2 发射侧

S4（`wake 0 6` 后 109.49 s；对照 S3_bad_nowake 103.35 s）：

| 量 | S3（坏，无 wake） | S4（wake 6 后） | 变化 |
|---|---|---|---|
| `BBH_QUEUE_TABLE[2].ingress` | 239（0xef240400） | **241**（0xf1240400） | **+2** |
| `BBH_TX_EGRESS_COUNTER[2]` | 238（0xee） | 238（0xee） | 0 |
| `diff` | 1 | **3** | +2 |
| q162 `PDFIFO_PTR` | 0x901（WR=1,RD=9） | **0x109**（WR=9,RD=1） | WR+2、RD+2（仍在满态 2 槽） |
| q162 DQM `HEAD` | 110372 | **110380** | **+8**（QM 又弹了 1 帧进 PDFIFO） |
| q162 DQM `TAIL` | 110468 | 110468 | 0 |
| pend | 96 | 88 | −8 |
| `schedq[2].prefetch_pd` | 0x30 (1) | 0x30 (1) | 净不变（若处理 2 个 PD，翻 2 次） |
| BBH_TX2 SRAMPD | 0 | 0 | 0 |
| c0 `PROF`/`WK` | 0x16000 / 0 | 0x16000 / 6 | — |

- **唯一会写 ingress_counter 的代码是 fw0 tx_task（w113-115）** → ingress +2 ⇒ **thread6 确实被踢醒并处理了 2 个 PD**（从 PDFIFO 取 2 个：RD+2；发 2 次 `bb_msg cmd=0x01` 给 `BB_ID_TX_XLMAC0_2_1G`；prefetch_pd 翻 2 次回到 0x30）。
- PDFIFO 的 WR 也 +2 ⇒ QM 在 runner 取走后立刻从 DQM 补了 2 槽（HEAD +8）。
- 但 **BBH_TX2 的 egress counter 纹丝不动、SRAMPD=0** ⇒ 交出去的 2 个 PD **没有被 BBH_TX2 发射**（diff 1→3）。
- 对照 §13.5 的 T1 kick：当时 BBH_TX2 `SRAMPD=2、SRAMBYTE=0`（"发了 2 个 0 字节 PD"），egress 也不动。两次共同点：**egress counter 永远不动；HEAD 冻结**。差别只在 BBH_TX2 自身计数是否记了那 2 个 PD。
- 所以"这一次 kick 推动了谁"的答案是：**thread6（fw0）确实跑了并正确完成了"取 PDFIFO→递增 ingress→发 `bb_msg cmd=0x01`"**，QM 也补了 PDFIFO；**没被推动的是 BBH_TX2 的发射**（egress）。这不是"diff=3<8 被跳过"，也不是"tx_task 送出 0 字节 PD"（0 字节是 T1 那次 BBH_TX2 侧记录的，S4 里 BBH_TX2 无任何记录）。此后没有新的自动唤醒（HEAD/PDFIFO/ingress 在 111.3/114.5 s 完全不变）。
- 门槛再确认：diff=3 < 8 → 若 thread6 再被唤醒，仍会继续处理（不会背压）；所以"不继续"的原因是**没有下一次唤醒**，不是门槛。

### 14.3 最终收口判定（Q3）

**(i) 根因归属**

1. **不是** tx_task 的 ingress/egress 门槛误判：坏 boot diff=1/3 <8，门是开的。
2. **不是** "QM DQM→PDFIFO 弹栈坏了"：QM 在 S4 立刻把 PDFIFO 补满（WR+2）、HEAD +8、NE/PR 正常；PDFIFO 满只是因为 runner 侧不再取。
3. 明确的两点停摆：
   - **BBH_TX2 不发射已交给它的 PD**：egress counter 从 S1(58 s) 到 S4(109 s) 恒为 238，ingress 已 239→241 → 至少 3 个 PD 卡在"已交未发"；BBH_TX2 调试计数 0（T1 那次 SRAMPD=2 但 SRAMBYTE=0）。
   - **thread6 没有后续自动唤醒**：S1–S3 期间 PDFIFO 已满（2 槽待取）而 HEAD/PDFIFO/prefetch 全冻结；只有 host 写 `CPU_WAKEUP=6` 才动一次（每次最多 2 个 PD = PDFIFO 容量），随后又停在 2 个 PD 之后。
4. 与 LAN1/q161 Type B 的关系：**同一族症状**（PDFIFO 差 8（=2 槽）、prefetch_pd 停在 1、HEAD 冻结、egress 不动），但 m9w34 的 ingress/egress 表现说明"QM 侧弹栈/runner 门槛"不是主因，**停摆在 runner→BBH_TX 的交付/发射段**；至于"是 fw0 发出的 PD 内容/目标有误，还是 BBH_TX2 自身状态机卡死"，现有数据不能二选一（T1 SRAMBYTE=0 偏向"PD 内容/长度有问题"；S4 无 SRAMPD 记录偏向"BBH_TX2 完全不动"）。

**(ii) host 还能不能外科恢复**

- **写 egress counter（把 0x1d50 改成 ingress−8 或 = ingress）——不可行且危险，明确不做**：
  1. 它是 BBH_TX 硬件维护的 DS 计数器，写它**不会让 BBH_TX2 发射任何东西**（发射停摆是下游状态机），只会伪造账本；
  2. 方向相反：门是"<8 处理"，把 diff 写到 8 → tx_task 反而走 `cmd=0x02` 退避路径（w205），更糟；把它写成 0 也只是让 tx_task 继续取空 PDFIFO；
  3. 0x1d40 表是 8 项共享（`ptr_addr=(0x1d40+i*8)>>3` 被 BBH_TX[i] RNR 配置引用），写错会污染别的队列的 gate。
- **已验证无效**：`wake 0 6` 只推进 ≤2 个 PD 且 BBH_TX2 不消费（不能恢复，只作诊断）；`btxrst 1 0x7fff`（BBH_TX1）打不到 q162 的 BBH_TX2。
- **尚未试、仍是唯一合理候选**：对 **BBH_TX2** 做 `TXRSTCMD` 复位（`btxrst 2 <bits>` 已支持：写 `0x82d08000 + 0xb0`；bits：bit0 CNTXTRST、bit1 PDFIFORST、bit2 DMAPTRRST、bit3 SDMAPTRRST、bit4 BPMFIFORST… 见 `XRDP_AG.h:2288-2352`）。若复位后 egress 恢复 → BBH_TX2 状态机卡死；若仍不动 → 疑 fw 交出的 PD/消息本身有问题。**风险**：复位 BBH_TX2 会冲掉队列里在途 PD（本来已卡住），可能瞬时影响该口；不碰 RX（与 QM 0x04 不同）。
- **QM_SW_RST_CTRL / EGRESS_FLUSH / xrdp_power_reset()+full re-init**：已知 QM 0x04 bit12 杀 RX（§30），整机 power reset 只能整机重启（重架成功率 ~50–66%），算"复位"不算"外科恢复"。

**(iii) 给用户的明确建议**

1. **默认 `lan_ports=0x2`（单口 LAN1）**。单口累计 46/47 好；多口（0xe）合并坏率：m9w28c 2/6 + m9w34 2/4 = **4/10 ≈ 40%**（样本小，CI 宽，勿当精确率）。多口留作显式参数/实验，不阻塞其他测试。
2. **多口若必须跑**：加 watchdog —— 判据 `TX consumed≥1 且 q162 DQM HEAD 5 s 内不动且 pend>16`（或更简单：ping 3 次失败且 TX 已发）→ 记日志（`txdiag 2`、0x2c08、0x1d50、PROF/PC）→ **整机复位**（reboot/PMB/HA 插座）。**不要**写 QM 0x04、不要写 0x1d50、不要在生产上写 `wake 0 6`。
3. **下一步只做 2 个实验**（下一镜像/下一次上板，都是低风险）：
   - **E-A（首推）**：坏 boot 现场 `btxrst 2 0x7fff`（或逐位 bit0→bit1→…），看 egress 是否开始增长、ping 是否恢复 → 定"BBH_TX2 状态机" vs "fw 消息/PD 内容"。先在好 boot 验证 `btxrst 2` 不伤该口。
   - **E-B**：坏 boot + `wake 0 6` 后立刻（1 s 内）拍 `txdiag 2`（BBH_TX2 0x700..0x73c 全计数）与 `mw 0 0x1d50` / `mw 0 0x2c08`：看有无 SRAMPD/SRAMBYTE/LENERR 等 → 判断那 2 个 PD 是否被 BBH_TX2 收下、长度是否 0。
4. **"等 core0 fw0 替换"不作为唯一出路**：m9w34 把主要疑点移到了 BBH_TX2 发射侧（egress 冻结 + SRAMPD 0），换 fw0 未必解决；先做 E-A 定性。

### 14.4 修正与新增引用

- **修正 §13.5**：门槛方向为 `<8 处理 / ≥8 退避`（此前只写了 "diff≥8 → cmd=0x02+睡" 而未明说另一侧，易被读成"跳过"）；并明确 `ingress_counter` 是 fw tx_task 的"已交 BBH_TX 队列"计数，与 DQM/PDFIFO 无关。S4 的 `schedq[1]` 0x110→0x130 是 **q161（schedq[1] 对应 q161）** 的正常翻转（keepalive 路径），q162（schedq[2]）始终 0x30。
- 新引用：
  - tx_task 门与计数：`/tmp/fw0.dis` 0x0178–0x01a0（word 94–104）、0x01c4–0x01d8（w113-118）、0x01dc–0x0220（PD 读/valid/prefetch）；`rnr-asm.py:86-98`（BR06_TO_MNEM）、`:300-330`（分支编码）。
  - CFE LAN 线程上下文（r8/r12/r9/r10/r11）：`CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_init.c:224-289`（LAN0 thread4 … LAN6 thread10；LAN2 thread6：r8=BBH_QUEUE_TABLE+2*4 | BASIC_SCHEDULER_TABLE_DS<<16、r12=(egress+2*8)<<16、r9=SCHEDULING_QUEUE_TABLE_ADDRESS<<16、r10=PD_FIFO|BASIC_RATE_LIMITER、r11=`BB_ID_TX_XLMAC0_2_1G|COMPLEX_SCHEDULER_TABLE<<16`、r16=tx_task_1st_wakeup<<16）。
  - BBH_TX RNR 配置：`CFE-0034-source/sdkroot/rdp/drivers/rdp_subsystem/BCM6858/data_path_init.c:658-717`（`get_ds_tm_rnr_id`=core 索引；`tcont_addr=0x2a28>>3`；`ptr_addr=(0x1d40+bbh_id*8)>>3`；`task_number=LAN0+bh_id`，bbh_id 0/4 取 `4-bbh_id`）。
  - BBH_TX 实例地址：驱动 `bcm6858_xrdp_main.c:1993` `BCM6858_BBH_TX_BASE_PHYS 0x82d00000`、:2994-2997 "inst 1 @0x82d04000, 2 @0x82d08000, 3 @0x82d0c000"，`BCM6858_BBH_TX_INST_STRIDE`；`btxrst` 支持 lport 选择：`bcm6858_xrdp_main.c:4545-4570`（`tx=bcm6858_bbh_tx_inst(priv,lport)`，写 `tx+0xb0`）。
  - `TXRSTCMD` 字段：`CFE-0034-source/sdkroot/rdp/drivers/rdp_subsystem/BCM6858/autogen/XRDP_AG.h:2288-2352`（bit0 CNTXTRST、bit1 PDFIFORST、bit2 DMAPTRRST、bit3 SDMAPTRRST、bit4 BPMFIFORST…）。
  - 现场数据：`port/owrt-test/logs/board-m9w34-t1.log:1343-1997`（S1–S4 的 schedq/PDFIFO/HEAD/TAIL/TV/DV/NE/PR/push/pop 原始行）；`:934-982`（boot 快照）；`board-m9w34-tables-summary.txt`。

## 15. m9w35 好 boot 对照：BBH_TX2 `TXRSTCMD` 位语义、为何 `0x7fff` 不自清、恢复序列与下一步

### 15.0 结论速览
- `BBH_TX+0xb0 = COMMON_CONFIGURATIONS_TXRSTCMD`（6858 偏移确认：`CFE-0034-source/sdkroot/rdp/drivers/rdp_subsystem/BCM6858/autogen/XRDP_AG.h:17754` `BBH_TX_COMMON_CONFIGURATIONS_TXRSTCMD_REG_OFFSET 0x000000b0`；:15422 的同名 `QM_BBH_TX_..._TXRSTCMD` 是 QM 空间 0x500b0 的 AG 视图，仓内无调用，勿碰）。
- SDK 字段级文本（6858/ gen-src / kernel-4.1.45 三份完全一致，`XRDP_BBH_TX_AG.c:1300-1674`）：bit0..14 每一位都写 **"Writing 1 to this register will reset <unit>. The reset is done immediately. Reading this register will always return 0."** → 规范语义是 **W1 脉冲、自清、读恒 0**。寄存器级：`"TX_RESET_COMMAND Register", "This register enables reset of internal units (for possible WA purposes)."`
- Broadcom 自身唯一用法也把它当脉冲：`fi_bl_drv_bbh_tx_reset(port, mask)` 只做一次 `BBH_TX_CONFIGURATIONS_TXRSTCMD_WRITE(port, units_to_reset_bitmask)`，**不等、不读、不写 0**（`CFE-0034-source/sdkroot/rdp/drivers/rdp_subsystem/BCM96838/rdp_drv_bbh.c:600-620`、`vendor/broadcom-sdk/rdp/drivers/rdp_subsystem/BCM4908/rdp_drv_bbh.c:699-716`；shell 入口 `drv_bbh_shell.c:418-441`）。SDK 内**不存在** "0x7fff→等→写 0" 这类序列。
- **但 6858 板上实测：写 0x7fff 后 +2.5 s、+205 s 读回仍 0x7fff（§47、`board-m9w35-good-ctl.log`），且 BBH_TX2 立刻停摆。** 结论：这一代芯片上这组位**不自清**，表现为**电平（保持复位）**或至少"SW 写 0 才清"；SDK 的 "read always returns 0" 文本与硬件不符。故唯一正确的软复位序列只能是：**`btxrstw 2 <bits>`（`bcm6858_xrdp_main.c:4568-4592`，`btxrstw <lport> <val>` 精确写 0xb0，可写 0）→ 等（≥数 µs~ms）→ `btxrstw 2 0` 释放**（并读回 0xb0 确认 0）。
- 复位不影响静态配置：写 0x7fff 后（+365 s wdump）BTX2 的 0x04/0x0c/0x10/0x18/0x20/0x24/0x28/0x2c/0x3c/0x400/0x450/0x604/0x608/0x60c/0x610 全部原样（值见 15.2），**无需重写**。

### 15.1 TXRSTCMD 位表（bit = 位数，`XRDP_BBH_TX_AG.c:1300+`）
bit0 `CNTXTRST` 分段上下文表；bit1 `PDFIFORST` PD FIFO；bit2 `DMAPTRRST` DMA 写指针；bit3 `SDMAPTRRST` SDMA 指针；bit4 `BPMFIFORST` BPM FIFO；bit5 `SBPMFIFORST` SBPM FIFO；bit6 `OKFIFORST` OK FIFO；bit7 `DDRFIFORST` DDR FIFO；bit8 `SRAMFIFORST` SRAM FIFO；bit9 `SKBPTRRST` SKB 指针；bit10 `STSFIFORST` EPON status FIFO（每队列 32 个）；bit11 `REQFIFORST` EPON req FIFO（8 项）；bit12 `MSGFIFORST` EPON/GPON MSG FIFO；bit13 `GNXTFIFORST` GET NEXT FIFO；bit14 `FBNFIFORST` FIRST BN FIFO；bit15..31 保留。→ 对 EMAC 口有用的只有 bit0/1/2/3/5/6/7/8/9/14；0x7fff 含 EPON/GPON 专用位，无必要。

### 15.2 好 boot 上的恢复/验证序列（寄存器偏移/值/顺序）
1. **先只清位**：`btxrstw 2 0x0` → 读回 0xb0（应 0）→ 等 100 ms → ping + `txdiag 2`。若 0x7fff 是"电平复位保持"，这一步就应让 TX 复活（配置未丢）。
2. 若不行：`btxrstw 2 0x7fff` → `udelay(50)` → `btxrstw 2 0x0` → 读回 0xb0=0 → `txdiag 2`+ping；仍不行则按 CFE `bbh_tx_init()` 对 bbh_id=2 **重写静态配置**（顺序与值 = m9w35 wdump 实测，`bcm6858_xrdp_main.c` 已有 `btx2 <off> <val>`（固定 BBH_TX2；`btxw <lport> <off> <val>` 通用））：`0x00` MACTYPE=0；`0x04` BBCFG_1=0x17301614；`0x08`=0；`0x0c` DDRCFG=0x20200001；`0x10` RNRCFG_1=0x00000545（tcont=0x2a28>>3）；`0x14`=0；`0x18` RNRCFG_2=0x000603aa（task=6、ptr=0x1d50>>3）；`0x1c`=0；`0x20` DMACFG=0x00100420；`0x24` SDMACFG=0x00100420；`0x28` SBPMCFG=0x00000c02；`0x2c` DDRTMBASEL=0x38000000；`0x34` DDRTMBASEH=0；`0x3c` DFIFOCTRL=0x12047c5e；`0x48` Q2RNR=0；`0x400` PDBASE=0x00090000；`0x450` PDSIZE=0x00080008；`0x500` PDWKUPH=0；`0x550` PD_BYTE_TH=0；`0x600` PD_BYTE_TH_EN=0；`0x604` PDEMPTY=1；`0x608` TXTHRESH=0x00490100；`0x60c` EEE=1；`0x610` TS=1。对应 CFE 源码：`CFE-0034-source/sdkroot/rdp/drivers/rdp_subsystem/BCM6858/data_path_init.c:658-717`（`bbh_tx_init`）+ `drivers/rdp_subsystem/xrdp/rdp_drv_bbh_tx.c:128-190`（`drv_bbh_tx_configuration_set`）。
3. 同步 runner 侧簿记（BBH 复位后其内部读指针回初值；`diff=(ingress−read)&0x7f` 必须重新对齐）：`mw 0 0x2c08 0x00240400`（BBH_QUEUE_TABLE[2]：byte3 ingress=0，保留 byte2=0x24、byte1=0x04）与 `mw 0 0x1d50 0x00000000`（EGRESS_COUNTER[2]）。注意 `mw` 是 `writel`（LE），字值按内存字节反序给：`[00 04 24 00]`→`0x00240400`。`0x1808`/`0x1810`（schedq[1]/[2]）**不要动**（prefetch_pd 是 fw 自己翻的）。
4. 对**坏 boot**（TXRSTCMD 本来读回 0x00000000）：跑同一序列（`btxrstw 2 0x7fff`→等→`btxrstw 2 0x0`，再视情况补 2/3 步）**值得试**：这是第一次在坏现场真正"抬复位再释放" BBH_TX2。若仍无效，则说明卡死状态不在 BBH_TX 自身可复位单元（更可能在 XLMAC 侧/UBUS 或 QM 侧）。

### 15.3 坏 boot 里 BBH_TX2 卡在哪 + 可做的单变量诱导
- 坏 boot 事实：BBH read pointer（0x1d50 字节0）停在 238、ingress（0x2c08 字节3）239（diff=1）、`SRAMPD=0 SRAMBYTE=0 LENERR=0` → **BBH_TX2 连 PD 都还没从自己的 PD FIFO 取走**（取走会写 0x1d50++）。卡点在 BBH_TX2 的"取 PD/发射"状态机，不在 runner（wake 能推 2 个 PD → ingress+2）。
- **BBH_TX1 与 BBH_TX2 的静态差异只有两处**（m9w35 wdump 实测）：`0x18` RNRCFG_2（task 5 vs 6，ptr 0x3a9 vs 0x3aa）与 `0x20/0x24` DMACFG/SDMACFG（0x00100410 vs 0x00100420）；其余 0x04/0x0c/0x10/0x28/0x2c/0x3c/0x400/0x450/0x500/0x550/0x600/0x604/0x608/0x60c/0x610/0xb8 全同。BBH_TX 无"端口 enable/门控/调度"的控制位（LAN 侧仅 PDBASE/PDSIZE/PDWKUPH/PD_BYTE_TH/PDEMPTY/TXTHRESH/EEE/TS），故"端口被 disable"不成立。
- 好 boot 上可做的单变量诱导（按信息量排序，均先用 `btxrstw 2 0` 复位释放，再 `txdiag 2`+ping）：
  1. **逐位 `btxrstw 2 <单 bit>`**（先 bit1 PDFIFORST、bit2 DMAPTRRST、bit14 FBNFIFORST、bit0 CNTXTRST）→ 看哪一位能复现"0 字节 PD×N → 停止取 PD"，直接定位坏 boot 卡的是哪种子单元；
  2. `btx2 0x60c 0`（关 EEE）、`btx2 0xb8 <v>`（CLK_GATE_CNTRL 现 0x0f200f01，改/关自动门控）→ 排除空闲门控/EEE（q162 已证明空闲 20 s+ 仍能首发，概率低但便宜）；
  3. 坏现场补拍 **XLMAC0 port2 TX 状态寄存器**（本期所有 dump 都没有 XLMAC 侧寄存器！）+ `BTX2[0x740..0x750]`（SWRDEN/SWRDADDR/SWRDDATA/DBGOUTREG，配合 0xb4 DBGSEL 读内部状态）。

### 15.4 对 s3b-impl `btxrstw` 计划的评估
- **安全、值得，且有一个免费验证点**：m9w35 的 t4 现在就是"写 0x7fff 后的诱导停摆态"——只要板子还在，直接 `btxrstw 2 0x0`（仅清位）看：读回是否变 0 和 TX 是否恢复，**不需要等坏 boot**；这能一次回答"0x7fff 是否电平复位保持 / 写 0 是否就是释放"。
- 若 `btxrstw 2 0x0` 后读回仍 0x7fff → 说明 0xb0 不可由 SW 清零（只能在 chip reset 清），此路封死，转 XLMAC 侧；若读回 0 且 TX 恢复 → 得到完整"抬复位→释放→（必要时重写静态+清计数）"配方，坏 boot 照做。
- 风险：写 0x7fff 会让该口停摆（已知），只用于实验口；只清位不会让好端口变坏。建议步骤化、每步读回 0xb0/0x10/0x18/0x400/0x450 并记 −1 个变量。
- 新引用：`XRDP_BBH_TX_AG.c:1300-1674`（TXRSTCMD 字段文本）、`:4788-4806`（寄存器描述）、`XRDP_AG.h:17754`（0xb0）、`xrdp_drv_bbh_tx_ag.c:1050`（setter）、`BCM96838/rdp_drv_bbh.c:600-620`（fi_bl reset 单写）、`BCM6858/data_path_init.c:658-717` + `rdp_drv_bbh_tx.c:128-190`（LAN bbh_tx_init 全序列）；`port/owrt-test/logs/board-m9w35-good-wdump-stuck.txt:59-84`（BTX1/BTX2 寄存器对照与 0xb0=0x7fff）；`docs/plans/M9-stage3-board-log.md:821-846`（§47）。

## 17. 七期：XRDP 整块复位入口、BBH_TX 触发/指针语义、XLMAC 侧、兜底（m9w36 后只读，编号按 lead 指定，§16 未用）

### 17.0 结论速览
1. **BBH_TX 没有"独立块"**：BBH_TX 是 **XRDP 大块**（PMB 设备 0x10c）内的子块，唯一块级复位 = **BPCM `SR_CONTROL`(偏移 10) 清/置低 8 位**（vendor `pmc_xrdp_init()` / kernel `bcm_pmc_xrdp_init()` / M8 `xrdp_power_reset()` 三处相同）；复位粒度 = XRDP(0x10c) 整块、XRDP_QM(0x10d)、RC_QUAD0..3(0x10e..0x111)，**不能只复位 BBH_TX**。复位后必须 `ubus_master_set_token_credits(RQ0..3,20,1)` → `bcm_ubus_config()` → 全量 `data_path_init`/restore（含 microcode 重载，若 quad 也被复位）——CFE 每次冷启就是这么干的（串口 `Toggle reset of XRDP core...` → `XRDP INIT start` → `data_path_init_basic: Restore HW configuration` / `access_log_restore: 11745 entries` → `XRDP INIT Done`，`CFE-0034-source/sdkroot/cfe/cfe/board/bcm63xx_ram/src/dev_bcm63xx_eth_impl3.c:409`）。M9 驱动 **没有** 这条路径（Stage2 只对 quad 按 reset_state 做 SR toggle，对 0x10c/0x10d 不做 SR toggle；不链接 `data_path_init`），所以**驱动内暂无 host 可达的块复位 + 重初始化**；短期兜底只能整机复位。
2. **BBH_TX 取 PD 的触发**由寄存器文档明确：`RNRCFG_1` = "The BBH requests a Packet descriptor from the Runner. The BBH writes the queue number in a predefined address at the Runner SRAM. The message serves also as a wake-up request to the Runner."；`RNRCFG_2` = "The Runner wont ACK the BBH; therefore the BBH wont wake the TX task. The Runner will push the PDs into the BBH (without any wakeup from the BBH). Each time that the BBH reads a PD from the PD FIFO, it will write the read pointer into a pre-defined address in the Runner. The pointer is 6 bits width... The BBH will drop PD when the FIFO is full... When the BBH will move from full to not full state, the BBH will wakeup the Runner."。→ **BBH_TX 读 PD FIFO 的唯一 host 不可见触发 = runner thread6 的 `bb_msg(cmd=0x01)`**（fw0 w192）；BBH_TX 内部 PD FIFO 指针（PDBASE/PDSIZE 指向的 9 槽环）**不可由 host 访问**，只能由 `TXRSTCMD` bit1 `PDFIFORST` / bit2 `DMAPTRRST` 复位。**host 写 `0x1d50=0` 无效且有害**（见 17.2 更正 §15.2 第 3 步）。
3. **XLMAC0 port2 侧不是当前卡点**：坏状态下 BBH_TX2 的 `0x1d50`（BBH 读完一个 PD 才 +1 的读指针）停住、`SRAMPD=0 SRAMBYTE=0 LENERR=0`，即 **BBH_TX 连自己的 PD FIFO 都还没取 PD**，根本没走到"发给 XLMAC/XLIF"这一步；`SRAMPD` 在 PD 被取走时必然 +1（m9w36 清 `TXRSTCMD` 瞬间发出挂着的 1 个 174 B 包时 `SRAMPD=1 SRAMBYTE=174` 即为证据）。XLMAC2 启动态（`CTRL=0x5003 MODE=0x20 TX_CTRL=0x0000c810 RX_CTRL=0x2400 RX_MAX=0x5f2 PAUSE=0xffe1c000 EEE=0`）好坏 boot 逐字段相同（t2/t3 与 t4/t5/t6 的 M9MP A4 行一致）。**缺口**：停摆后没抓过 XLMAC2 / `XLIF_TX_IF`(idx2 @0x82d2b440) / `BTX2[0x700..0x760]` 调试计数——下一轮补拍。

### 17.1 Q1：host 可达的块复位入口（BPCM SR_CONTROL）与驱动现状
**PMB 设备**（`vendor/broadcom-sdk/shared/opensource/include/pmc/pmc_drv.h:787-800`，`PMB_ADDR_X = id | PMB_BUS_X << 8`）：
| 设备 | PMB 地址 | 内含（据 vendor/M8） |
|---|---|---|
| `XRDP` | **0x10c** | BBH_TX / BBH_RX / FPM / SBPM / DSPTCHR / XLIF / CNPL / DMA … |
| `XRDP_QM` | **0x10d** | QM / DQM |
| `XRDP_RC_QUAD0..3` | **0x10e / 0x10f / 0x110 / 0x111** | runner 4 核 quad（core0=core0 fw0、core1、core2、core3） |

**vendor 原文序列（96858 分支）** `vendor/broadcom-sdk/shared/opensource/pmc/impl1/pmc_xrdp.c:109-181`：
1. `PowerOnDevice(PMB_ADDR_XRDP / _QM / _RC_QUAD0..3)`；
2. 逐个设备：读 `sr_control` → `reg &= 0xFFFFFF00` → 写回（:117-140）；
3. 逐个设备：读 `sr_control` → `reg |= 0xff` → 写回（:146-170；QM 在 :152 直接写 `0xff`）；
4. `ubus_master_set_token_credits(MST_PORT_NODE_RQ0..3, 20, 1)`（:177-180，注释 "Quads credits to UBUS VPB must be given after core reset"）。

**同一套逻辑的三个副本**：
- kernel：`immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/bcm6858-drivers/support/bcm_pmc.c:251-288` `bcm_pmc_xrdp_init()`（`bcm_pmc_power_on_device()` :188-220 → `bcm_pmc_toggle_sr_reset()` :223-249，`BPCM_REG_SR_CONTROL=10`、清 `0xffffff00`/置 `0xff` → RQ0..3 token 20）；
- M8 probe：`port/xrdp/xrdp_m3_probe_main.c:1229-1232`（devs 表）+ `:1760-1831` `xrdp_power_reset()`（`bpcm_sr_clear` / `bpcm_sr_release` + token 20），随后 `bcm_ubus_config()`（`.../bcm6858-drivers/support/bcm_ubus_credits.c:224-257`）与全量 `data_path_init()`；
- CFE 启动：串口 `Toggle reset of XRDP core...` + `XRDP INIT start`（`dev_bcm63xx_eth_impl3.c:409`）+ `data_path_init_basic: Restore HW configuration`（`access_log_restore: 11745 entries`）→ 证明"整块复位 + 重放初始化"是每次冷启的常规路径（也解释了为什么 CFE 的 DS/QM 配置能活在 M9 驱动里）。

**M9 驱动现状**（`.../linux-6.18.64/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_xrdp_main.c`）：
- 有 BPCM 原语 `bcm6858_bpcm_xfer(priv, dev, off, &val, write)`（:966-1030，PMBM direct）与常量（:230-241：`BPCM_REG_CAPABILITIES=1`、`BPCM_REG_SR_CONTROL=10`、`BPCM_REG_ZONE(i)=16+4i`、`DPG_CTL_EN BIT(8)`、`PWR_DN_REQ BIT(9)`、`PWR_UP_REQ BIT(10)`、`MEM_PWR_CTL_EN BIT(11)`、`BLK_RESET_ASSERT BIT(12)`、`PWR_OFF_STATE BIT(25)`、`PWR_ON_STATE BIT(26)`、`RESET_STATE BIT(31)`）；
- Stage2 S2-1a（:5756-5836）：6 个 dev 的每个 zone，若**不在** `PWR_ON_STATE` 才写 `(zone & ~PWR_DN_REQ) | DPG_CTL_EN | PWR_UP_REQ | MEM_PWR_CTL_EN | BLK_RESET_ASSERT`，等 ON；已 ON 则只打日志跳过；
- Stage2 S2-1a2（:5837-5925）：**只对 4 个 QUAD**（0x10e..0x111）在 `reset_state`(bit31) 置位时做 `SR_CONTROL` 清/置 0xff（重放上电、最多 3 次）；
- Stage2 S2-1b（:5922-5945）：对 0x10c 只做"读 sr 再写回同值"的写路径测试；**从不写 `sr_control` 的复位位给 0x10c/0x10d**；
- Stage2 S2-1c（:5947+）：clock gate 写/恢复：`BBH_TX+0xb8`、`BBH_RX+0x78`、`QM+0x500`、`DSPTCHR+0x0c`；
- **不链接 `data_path_init`**（`Makefile`: `bcm6858_xrdp-y := bcm6858_xrdp_main.o`）；注释 :1341-1347 列明缺三块：`ubus_bridge_init()`（`data_path_init.c:628`）、`kitchen_init()`（:2320/2321）、`runner_init()` token credits，以及 `bcm_ubus_config()` RQ0..3 窗口。
- 驱动不碰 XLIF（grep xlif 无命中）。

**"只复位 BBH_TX"是否可行**：不可行——PMB 粒度只有 XRDP 整块；XRDP 内部没有 BBH 子块复位（见 17.2 的寄存器面：`XRDP_AG.h` 块前缀仅 BAC/BBH(排队+流控)/CNPL/DEBUG/DMA/DQM/DSPTCHR/FPM/HASH/NATC/PSRAM/QM/RNR/SBPM/TCAM/UBUS/XLIF，无 BBH reset/en 位）。最小可用单元若要做成 host 路径，必须是 **XRDP(0x10c) + XRDP_QM(0x10d) + RC_QUAD0..3 复位 → token credits 20 → `bcm_ubus_config()` → 重放 `data_path_init`（含 `drv_rnr_load_microcode` 重载 CFE fw0/1/2 与 context）**，即 M8 probe 已验证过的组合（M8 netdev TX/RX 通）；仅复位 0x10c 会把 QM/runner 的 `PDFIFO_PTR`、runner SRAM 表、microcode 留在旧态，反而制造更大的不一致。**只复位 0x10c + 只重跑 `bbh_tx_init` 不可行**（FPM/SBPM/RX/DMA/UBUS 也被清）。

### 17.2 Q2：BBH_TX 读 PD FIFO 的触发条件、指针语义、0x1d50/0x2c08/PD FIFO 谁写
**寄存器原文**（`.../BCM6858/autogen/bbh_tx/XRDP_BBH_TX_AG.c:4363-4450`）：
- `RNRCFG_1`（0x10，值 0x00000545）= "PD_RNR_CFG_1：The BBH requests a Packet descriptor from the Runner. The BBH writes the queue number in a predefined address at the Runner SRAM. The message serves also as a wake-up request to the Runner. … TCONTADDR = queue index address（8 字节单位）…"（另含 SKBADDR：绝对地址发送时 BBH 往 Runner SRAM 写 6 bit 读计数器）；
- `RNRCFG_2`（0x18，值 0x000603aa）= "PD_RNR_CFG_2：PD transfer process：-The Runner wont ACK the BBH; therefore the BBH wont wake the TX task. -The Runner will push the PDs into the BBH (without any wakeup from the BBH). -Each time that the BBH reads a PD from the PD FIFO, it will write the read pointer into a pre-defined address in the Runner. The pointer is 6 bits width (one bit larger than needed to distinguish between full and empty). -The Runner should manage the congestion over the PD FIFO (in the BBH) by reading the BBH read pointer prior to each PD write. -PD drop should be done by the Runner only. The BBH will drop PD when the FIFO is full and will count each drop. -There will be a full threshold, which can be smaller than the actual size of the FIFO. When the BBH will move from full to not full state, the BBH will wakeup the Runner."；字段 `TASK`="The number of the task that is responsible for sending PDs to the BBH"（Local 计算 = 6）。
- LAN 配置寄存器（`:4780+` 与字段表）：`PDBASE`（`base0|base1<<16`；CFE 值 0x00090000 → queue0 base 0、queue1 base 9）；`PDSIZE`（`size0|size1<<16`，值 0x00080008 → 各 8+1=9 槽，每队列一个 PD FIFO，全 LAN 口共用）；`PDEMPTY`=1；`PDWKUPH`（"The wakeup threshold of the PD FIFO for queue 0. A value of n refers to n+1. Relevant only for EPON BBH."）；`PD_BYTE_TH`（"The BBH requests PDs from the Runner and maintains a pre-fetch PDs FIFO…"）；`TXTHRESH`（"The BBH TX will not start to transmit data towards the XLMAC until the amount of data in the TX FIFO is larger than the threshold OR if there is a complete packet in the FIFO"）；`EEE`；`TS`。
- **BBH_TX 的 LAN 侧没有任何 enable/disable/valid/ring 指针寄存器**（`BBCFG_1_TX` 仅 DMASRC[5:0]/SDMASRC[13:8]/SBPMSRC[21:16]/FPMSRC[29:24]；`Q2RNR` 仅 Q0/Q1 队列号；`BBROUTE`/`ARB_CFG`/`DDMACFG` 为路由/仲裁/流水）。所以 host 侧不存在"让 BBH_TX 去取 PD"的开关；触发只能来自 runner 的 `bb_msg`（fw0 thread6/tx_task w192 `bb_msg r20,r11,r18,b14=1,b13=0,cmd=0x01` → `BB_ID_XLMAC* | COMPLEX_SCHEDULER_TABLE<<16`）以及 BBH 内部空/满状态机。
- **BBH 写 runner 的两个地址（host 不应改）**：`RNRCFG_1.TCONTADDR = 0x2a28>>3 = 0x545` → `0x2a28`（BBH_TX_QUEUE_ID_TABLE：bytes_in_bbh[31:8] + queue[7:0]，m9w33b2 t1 实测 0x002c0300=812B/queue0）；`RNRCFG_2.PTRADDR = 0x1d50>>3 = 0x3aa` → `0x1d50`（`BBH_TX_EGRESS_COUNTER_TABLE[bbh2]`，6 bit 读指针，BBH 每**读完**一个 PD 就 +1）。
- **更正 §15.2 第 3 步**：`mw 0 0x1d50 0` 是错的——`0x1d50` 是 BBH→runner 的"已消耗计数"，fw0 thread6 的入口门控（w94-104，`diff = (ingress − read) & 0x7f ≥ 8 → bb_msg cmd=0x02 + ctx_sleep 0x178`）以它为基准；host 把它清 0 只会让 `diff = ingress(288) ≥ 8`，**把本可运行的线程6 关进睡眠**。`0x2c08`（`0x2c00+2*4` 的 byte3 = ingress）是 runner/update_fifo 侧维护的"已交给 BBH 队列的 PD 数"，同样不该由 host 写。二者只有 BBH 复位（TXRSTCMD 或整块）后由两端重新对齐才有意义；**在不知道 runner 侧 ingress 是否正确的前提下不要清**。
- 结论：**不存在 host 侧"补一下 BBH_TX PD FIFO 指针"的动作**；BBH_TX 的内部 PD FIFO 读指针只能靠 `TXRSTCMD` bit1/bit2 清（m9w36 已证：清 `TXRSTCMD` 只让挂着的 1 个 PD 发出，随后立即停摆，不能恢复）。

### 17.3 Q3：XLMAC0 port2 TX 侧会是真卡点吗？——否（就现有坏态而言），但要补拍
- XLMAC 侧寄存器（驱动 `bcm6858_xlmac_base()`：`lport + (port&3)*0x400`，port2 → `lport+0x800`；`bcm6858_xrdp_main.c:2000-2016`）：`CTRL 0x00`、`MODE 0x08`、`TX_CTRL 0x20`、`TX_MAC_SA 0x28`、`RX_CTRL 0x30`、`RX_MAC_SA 0x38`、`RX_MAX_SIZE 0x40`、`PAUSE_CTRL 0x68`、`EEE_CTRL 0xd0`。m9w28c 四个日志的 `M9MP[boot] A4` 行同值（`CTRL=0x5003 MODE=0x20 TX_CTRL=0x0000c810 RX_CTRL=0x2400 RX_MAX=0x5f2 PAUSE=0xffe1c000 EEE=0`），t2/t3 与 t4/t5/t6 无差异；**停摆后没有 XLMAC 行**。
- XRDP→XLMAC 接口 `XLIF_TX_IF`：8 实例 `0x82d2b040 + i*0x200`（i = BBH_ID 0..7，i=2 → **0x82d2b440**；`.../autogen/xlif/XRDP_XLIF_TX_IF_AG.c:611-620`、`rdp_platform.h:144-156`）：`0x00 IF_ENABLE`（bit0 DISABLE_WITH_CREDITS、bit1 DISABLE_WO_CREDITS，0=使能）、`0x04 READ_CREDITS`、`0x08 SET_CREDITS`、`0x0c OUT_CTRL`、`0x10 URUN_PORT_ENABLE`（bit0）、`0x14 TX_THRESHOLD`（"TX threshold for the TX CDC FIFO in units of 128 bit；TX CDC FIFO depth is 16 entries"）。CFE `rdp_block_enable()`（`CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdp_subsystem/BCM6858/data_path_init.c:1708-1774`）对全部 8 口写 `if_enable(0,0)`（使能）、`urun_port_enable(0)`（**关闭**欠载保护）、`tx_threshold(12)`，并 `bbh_rx.enable_set(1,1)`、`dsptchr_reorder_cfg_set(1,1)`、`qm_enable_ctrl(0x307)`、`ubus_mstr_en_set(0/1,1)`、`rnr_regs_rnr_enable_set(idx,1)`。
- **为何不是当前卡点**：`0x1d50` 停住 + `SRAMPD=0/SRAMBYTE=0` 说明 BBH_TX2 从未从自己的 PD FIFO 取走 PD；`SRAMPD` 计数点在被取的 PD 送 XLMAC 之前（m9w36 清复位后 `SRAMPD=1/SRAMBYTE=174` 是挂着的 1 个 174 B 包被发出）；因此"XLMAC 不发"解释不了"PD 不被取"。`TXTHRESH` 文档明确"有完整包就发"，只影响延迟不影响取 PD。
- **但要补的证据**（m9w28c 日志没有）：`XLMAC2` 全部寄存器（尤其 `TX_CTRL`/`CTRL`，与好 boot 对照）、`XLIF_TX_IF[2]`（0x82d2b440 的 6 个寄存器，看 IF_ENABLE 是否被谁改、READ_CREDITS 是否 0/卡住、TX_THRESHOLD 是否变）、`BTX2[0x700..0x75c]`（SRAMPD/DDRPD/PDDROP/STSCNT/STSDROP/MSGCNT/MSGDROP/GETNEXTNULL/FLUSHPKTS/LENERR/AGGRLENERR/SRAMPKT/DDRPKT/SRAMBYTE/DDRBYTE + SWRDEN/SWRDADDR/SWRDDATA/DBGOUTREG，配合 0xb4 DBGSEL=1..7 可读内部状态）、BBH_TX2 全部 0x00..0xb8 与 LAN 0x400..0x610（与好 boot 逐字对照）。
- **其它 TX 指针**（runner MEM）：`0x1380` core2 CPU_TX ring 描述符（host→core2）；`0x1200` core2 TX flow 表；`0x1580` core2 global regs 表；`0x1d40+bbh*8` BBH_TX_EGRESS_COUNTER（BBH 读指针）；`0x2c00+bbh*4` BBH_QUEUE_TABLE（byte3 ingress、byte2 destination、byte1 sched、byte0 prio/mirror）；`0x15c0/0x1600` update_fifo（g4/g5，未用）；`0x1640/0x1680` PD_FIFO（g4/g5，未用）；`0x0000` PD_FIFO 表（2 槽/队列，fw 私有）；`0x1800/0x1808` schedq；`0x2a40` UPDATE_FIFO 表。**没有第三个 BBH 可见的 TX 指针**。

### 17.4 兜底：坏 boot 的复位选择与风险
- **现实结论**：M9 驱动当前 **无 host 可达的完整"XRDP 块复位 + 重初始化"**（只有 BPCM 原语、没有 `data_path_init` 链接、没有 0x10c/0x10d 的 SR toggle）。所以"坏 boot 现场恢复"要么：
  1. **整机复位**（HA 断電/`reboot`）——唯一现成手段；注意坏 boot 概率 ~25–50%，重启不一定落好 boot（m9w28c 6 次 4 好 2 坏；m9w33b2 8 次 7 好 1 坏）。
  2. **驱动加"块复位 + 重放"路径**（大改，不建议近期）：对齐 M8 probe：`bcm6858_bpcm_xfer` 写 0x10c/0x10d/quads 的 `sr_control`（清→置 0xff，vendor 顺序；见 17.1）+ `ag_drv_ubus_master_set_token_credits`（`ubus_master_set_token_credits(RQ0..3,20,1)`）+ `bcm_ubus_config()` + 链接 gen-src GPL 对象（`rdd_init.o`, `data_path_init.o`, `rdp_drv_rnr.o`, `runner_fw_*.o`, `rdp_drv_bbh_tx.o`, `rdp_drv_bbh_rx.o`, `rdp_drv_qm.o`, `rdp_drv_fpm.o`, …）并跑 `data_path_init`（含 `drv_rnr_load_microcode` 重载 CFE fw0/1/2 与 context、`rdp_block_enable` 的 XLIF/QM/RNR 使能）。风险：任何一步错/顺序差（尤其 **RQ0..3 token credits 必须在 core reset 之后**、`bcm_ubus_config()` 必须在复位后、FPM/SBPM 池 free-list 重分配）会连 RX 一起死，且需要整机复位才能救回；M8 probe 已证明这条路径可工作（但 M8 只测了 LAN1、单口、netdev 路径）。
  3. **中间路线（中风险，可作为实验）**：只复位 `XRDP_QM`(0x10d) + `RC_QUAD0..3`？——不行，BBH_TX 在 0x10c 里；只复位 `XRDP`(0x10c) 会清 FPM/SBPM/BBH_RX/DMA/UBUS 等 RX 依赖。都不成立。
- **最小可试寄存器序列（若 s3b-impl 愿意在驱动里加一个 debugfs `xrdprst` 用于块复位实验）**，顺序对齐 vendor：
  1. 记下 `0x10c`（XRDP）`SR_CONTROL`、0x10d、quads 的 `zone0`/`sr` 原值（只读取证）；
  2. 对 6 个 dev：`sr & ~0xff` 写 → 读 → `sr | 0xff` 写（vendor 顺序；QM 可直写 `0xff`）→ 读回确认；
  3. 4× `ubus_master_set_token_credits(MST_PORT_NODE_RQ0..3, 20, 1)`；
  4. `bcm_ubus_config()`（RQ0..3 VPB base/mask）；
  5. 重放 `data_path_init`（含 microcode/context/DS/QM/BBH/XLMAC/XLIF 使能）；
  6. 读回 `RNR GLOBAL_CTRL` 各核 EN、`QM_ENABLE_CTRL=0x307`、`BBH_TX2 RNRCFG_1=0x545/RNRCFG_2=0x603aa`、`XLIF_TX_IF[2].IF_ENABLE=0` 自检。
- 风险评估：步骤 2–4 是 vendor 冷启原文；step 5 是最重的一步（需要 GPL 对象链接进内核，且 CFE 的 fw0/1/2 微码必须与驱动的 DS 布局一致——注意 M9 驱动用的是 **CFE 旧布局**（`old(CFE-stock-fw)`：g4 0x1640/0x15c0、g5 0x1680/0x1600、mem2 0x1200/0x1340），而 gen-src `data_path_init` 用 **新布局**（`new(M8-rdd-fw)`）；若直接跑 gen-src `data_path_init`，必须同时换 fw0/1/2 为 gen-src 版本（`port/xrdp/gen-src/rdp_subsystem/runner_fw_*.c`）和对应 context，否则 DS 布局错位）。**这也是 M8 probe 能用 gen-src、而 M9 驱动不能直接照搬的原因。**

### 17.5 本轮新增/校正引用
- `vendor/broadcom-sdk/shared/opensource/pmc/impl1/pmc_xrdp.c:109-181`；`.../include/pmc/pmc_drv.h:787-800`；`immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/bcm6858-drivers/support/bcm_pmc.c:188-288`；`.../support/bcm_ubus_credits.c:224-257`；`port/xrdp/xrdp_m3_probe_main.c:1229-1232,1760-1831`；`CFE-0034-source/sdkroot/cfe/cfe/board/bcm63xx_ram/src/dev_bcm63xx_eth_impl3.c:409`。
- `CFE-0034-source/sdkroot/rdp/drivers/rdp_subsystem/BCM6858/data_path_init.c:658-738`（`bbh_tx_init`）、`:1708-1774`（`rdp_block_enable`）、`:1828`（调用点）；`.../drivers/rdp_subsystem/xrdp/rdp_drv_bbh_tx.c:67-106,128-190`；`.../BCM6858/data_path_init.h:150-152,162`。
- `.../BCM6858/autogen/bbh_tx/XRDP_BBH_TX_AG.c:4363-4450`（RNRCFG 描述）、`:4780-4800`（LAN 寄存器描述）、`:6409-6421`（`BBH_TX_ADDRS`）、`:1300-1674`（TXRSTCMD 字段）；`.../autogen/xlif/XRDP_XLIF_TX_IF_AG.c:37-330,611-620`；`.../BCM6858/rdp_platform.h:80-86,144-156`；`.../autogen/XRDP_AG.h:17754`（TXRSTCMD 0xb0）。
- `.../linux-6.18.64/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_xrdp_main.c:230-241,966-1030,1341-1347,2000-2016,5750-5945`；`port/owrt-test/logs/board-m9w28c-t2.log:866-880,938-940`；`port/owrt-test/logs/board-m9w36-t1.log:895-903,1246-1258,1391,1440,1448,1532,1703,1721-1741,1963-1986,2018-2034`。
- 更正：§15.2 第 3 步"`mw 0 0x1d50 0`"**不要做**（见 17.2）；§15.4 的 `btxrstw 2 0x0` 验证结论已在 m9w36 得到（清位成功但 TX 未恢复）。

## 18. 收束（m9w37/37b 数据）：BBH_TX2 取 PD/发送引擎停住，非 credit/watermark，主机无可写 re-arm

依据：`port/owrt-test/logs/board-m9w37-{t2,t4,t5,t6}.log`、`board-m9w37b-t1.log`、`board-m9w36-t1.log`；`M9-stage3-board-log.md §49–§50`；`M9-WRAPUP.md §0.2`。

### 18.1 坏 vs 好 boot 关键量
| 量 | 坏 t2 42.4s / 88.9s | 坏 t5 43.8s / 90.3s | 坏 37b-t1 41.4s | 好 t4 44.6s | 好 t6 44.6s | 好 36 38.3s |
|---|---|---|---|---|---|---|
| `1d48`（TX1 egress） | 0x7a / 0x57 | 0x9b / 0x88 | 0xa9 | 0xa5 | 0xa7 | 0x87 |
| `1d50`（TX2 egress） | 0xee / 0xee | 0xee / 0xee | 0xf1 | 0x03 | 0x03 | 0xfa→0xfc |
| `2c08` byte3（TX2 ingress） | 0xef / 0xf1 | 0xef / 0xf1 | 0xf2 | 0x03 | 0x03 | — |
| ingress − egress | 1 / 3 | 1 / 3 | 1 | 0 | 0 | 0 |
| TX2 SRAMPD / SRAMBYTE（自 boot-pre 清零） | 11 / 820 | 11 / 772 | 14 / 1124 | 5 / 490 | — | 22 / 2698 |
| q162 `PDFIFO_PTR`（2-bit 计数） | 0x901=(1,3) 满 | 同 | 同 | 0x909=(3,3) | 0x909 | 0x101 |
| q162 DQM head / tail | 110372→110380 / 110412→110524 | 110372 / 110508 | 110384 / 冻结 | 110444=110444 | — | — |

- `1d40` 表 = `IMAGE_0_DS_TM_BBH_TX_EGRESS_COUNTER_TABLE`（8 项×8B，byte0 为 8-bit 计数；`bbh_id→+bbh_id*8`，id 0/4 特例，`CFE-0034-source/sdkroot/rdp/drivers/rdp_subsystem/BCM6858/data_path_init.c:1014-1018`；`RDD_BBH_TX_EGRESS_COUNTER_ENTRY_DTS` `rdd_data_structures_auto.h:589-603`）。`1d48`=TX1、`1d50`=TX2，**各自独立的 8-bit 计数**（TX1 以 ka 速率 ~5/s 递增）→ "差 0x74/0x9c" 无意义；TX2 停摆后恒定 → BBH_TX2 再未从 PD FIFO 取 PD。初值取 CFE 遗留（好 t4/t6 均 3、m9w36 为 0xfa），**只能看差值与是否在动**。
- `2c00[i]` byte3 = `ingress_counter`（`rdd_data_structures_auto.h:1412-1459`），由 **fw0 thread6** 在 w113-115 写（在 w121 检查 PD valid 之前 +1）。坏 boot `2c08`=239/241、`1d50`=238 → **差 1~3 个 PD = 仍留在 BBH_TX2 PD FIFO（`PDBASE=0x90000`→base1=9，`PDSIZE=0x80008`→size1=8）里的未取 PD**；好 boot 差 0。
- fw0 门槛（w98-104）：`diff=(ingress−egress)&0x7f`；`diff≥8` 才 sleep（w205-206），`diff<8` 继续（w104）→ 1~3 时**门是开的**，不是 runner 水位拦截；FIFO 8 格只占 1~3。
- TX2 丢弃/错误计数（PDDROP/STSDROP/MSGDROP/GETNEXTNULL/FLUSHPKTS/LENERR/DDRPD）全 0；`AGGRLENERR=2` 好 boot 相同 → 无"满即丢/错"迹象。停止前取的 PD 数 11/11/14（不等），诱导（`btxrst 0x7fff`）是 6–8 个 0 字节 PD 后停 → 非固定额度。
- `0x740..0x75c`：0x740/0x744/0x748=SWRDEN/SWRDADDR/SWRDDATA，0x750=DBGOUTREG；**0x74c/0x754/0x758/0x75c 不在 AG 寄存器表**（debug 区止于 0x750，`XRDP_AG.h:17845-17900`）。`0x754=0x7001` 恒定、`0x75c` 每 boot/实例不同（pre 0x8020、好 0x1004、坏 0x107c16/0x11183e）→ 未定义读，**不作信号**。

### 18.2 四问结论
1. **不是 credit/watermark**：是 **BBH_TX2 的"取 PD→发送"状态机停住**（egress 冻结、FIFO 里 1~3 个 PD 不取、不丢不报错、SRAMPD 恒 0），上游 runner/QM 仍活（host `wake 0 6`/`mp_tx` 后 ingress +2、PDFIFO/DQM 再被填满 = 背压）。好 boot 可长期连续取（TX1 每秒 ~5 个不断、TX2 SRAMPD 22+）。无主机可见水位/配额耗尽；内部机理（MAC 请求↔PD 配对/聚合/credit 返还）不可观测、未定。
2. `1d50`/`1d48` = 各实例 PD 取用计数（见 18.1）；`0x754/0x75c` = 未定义寄存器（见 18.1）。
3. **无主机可写 re-arm**：BBH_TX 可写项全是静态配置（MACTYPE/BBCFG/DDRCFG/RNRCFG/DMACFG/SDMACFG/SBPMCFG/DDRTMBASE/DFIFOCTRL/ARB_CFG/BBROUTE/Q2RNR/CLK_GATE + LAN PDBASE/PDSIZE/PDEMPTY/TXTHRESH/EEE/TS）；`TXRSTCMD`(0xb0) 已在 m9w36/m9w37 试过（0x7fff + 清位 + 静态重写 old==new）无效；0x740..0x75c 为调试读口；FPM pool 使能与 TX egress 无关。→ **恢复只能块级复位（BPCM SR_CONTROL）或整机复位**。
4. **定性**：多口 Type B = **BBH_TX2（LAN3/lport2/q162）egress 引擎停住**：不取 PD、不发送、不丢不报错；PDFIFO 满/DQM 头冻结是下游回压。**SR_CONTROL 全复位 + `data_path_init` 重走**：原理可行（`vendor/broadcom-sdk/shared/opensource/pmc/impl1/pmc_xrdp.c:116-180` 6 路 SR 清/放 + power-on；M8 probe `port/xrdp/xrdp_m3_probe_main.c:1760-1831` 已验证 + `bcm_ubus_config` + gen-src `data_path_init()`），但成本/风险高：(a) 连带复位 RX/全端口（m9w17c 已证 QM bit12 会打死 RX），须停流+全量重建；(b) 内核只链 `bcm6858_xrdp_main.o`，要引入 vendor 初始化与 GPL 对象（`rdd_init.o`、`runner_fw_*.c`），且 **gen-src 新布局/fw 与 M9 现用 CFE 旧布局/fw0 不兼容**（§17.4），等于在内核里重写 CFE 初始化（数周级，回归覆盖 RX/TX/多口/offload）；(c) 重启后仍需 stage2/3 全套重配。**建议：不做热复位恢复，保持整机复位**；除非"不重启恢复"成为硬需求再立项。

### 18.3 下一步只读/安全单变量实验
- E1：停摆现场只写 `btxrst 2 0x7fff` 后**立即**读 `1d50`/`2c08`/PDFIFO/DQM（m9w37 只在 60s 后读）→ 看 TXRSTCMD 是否让 egress 计数跳回 ingress。
- E2：停摆现场逐位 `btxrst 2 0x1`（CNTXTRST）/`0x10`（SDMAPTRRST）等，看哪一位能解 → 定位卡住子单元。
- E3（安全）：好 boot 停摆前统计 `1d50` 增量 vs TX2 发包数，确认 egress=PD 取用数（验证 18.1 语义）。
- E4（安全）：坏 boot 多次 `rw 0 0x04 6`/`wake 0 6`，每次记 ingress/PDFIFO/HEAD → 证"纯背压、无累积恶化"。
