# EC arbiter / DDR FIFO 与 t13 D3 卡死分析（task-111）

> 范围：只读分析 BGW320（BCM6858）6.18 XRDP 数据面，回答 task-111 四问。
> 结论先行：**q268/t13 停摆的直接根因已由 p139 实测锁定为 probe 的 `xrdp_power_reset()` 把 Runner-quad UBUS master（RQ0..3）的 decode windows 清零**；EC arbiter 的 `ddr_hdr` 3 笔残留是“请求已被接收但无法经 UBUS 完成”的下游表象，不是 EC FIFO 自身故障。修复验证方向是在 `xrdp_power_reset()` 后、`data_path_init()` 前重调 `bcm_ubus_config()`（p140 已实现开关）。

## 0. 证据文件与 sha256

| 文件 | 大小 | sha256 | 用途 |
|---|---:|---|---|
| `port/owrt-test/logs/p139-stock-quad-ubus.txt` | 14253 | `843b490dca1c5dcc93ab8f465473f7d8ce63ba15a738e32d4910f8820c196904` | stock 有流量 QUAD/BIU/RQ0 基线与 FIFO 对比 |
| `port/owrt-test/logs/p139-stock-quad-ubus-rq.txt` | 11970 | `109bddacf8aaa8e5139129558e21834cac6e55cb73d028bf2c1e63a81fba18ac` | stock RQ0..RQ3 decode windows 对照 |
| `port/owrt-test/logs/p139-probe-quad-ubus.txt` | 14269 | `58aed7075f1164dcd4a3ffedbb41dfcdd65d669095c88d0f7739ea653292b999` | 旧 probe boot（stage3+流量后）QUAD/RQ0 异常冻结态 |
| `port/owrt-test/logs/p139probe-pre-quad-run.txt` | 31097 | `3198efdef5de3578cdc987dc202268779419897a56f4745afd232abaf1ec7eba` | 新冷启 probe，**stage2 前**（仅 boot 配置） |
| `port/owrt-test/logs/p139probe-post-quad-run.txt` | 15550 | `3382dcad6ec790fe384ca27e31f7bd5dd10d68aec311b80a199b1fa703d4879a` | 新冷启 probe，stage2 未运行前重复基线（未变） |
| `port/owrt-test/logs/p139-probe-before-stage2-rq.txt` | 11776 | `2af358c0ecb323b22839136a4153a1fc5d95029e0fb1ea8de2327cc8f2d8196c` | stage2 前 RQ0..RQ3 windows 正常 |
| `port/owrt-test/logs/p139-probe-after-stage2-rq.txt` | 11795 | `6fab8fdb6565c09b70e7daa8790593021d38e2c39ea378a179f1aae37b78da00` | **stage2 power/reset 后 RQ0..RQ3 windows 全 0** |
| `port/owrt-test/logs/p139probe-post2-quad-cat.txt` | 30737 | `ec5606f2592f30625a2382f1a9001ff4de4b906f14bb84476b906aee9c4ee3ed` | stage2 后 QUAD/RQ0..3 完整 dump |
| `port/owrt-test/logs/p139-probe-after-ubusrestore-rq.txt` | 720 | `33beb9da2752232569e842d8a8c0500bb1724119c4794b4678db7490023339c7` | 调 `bcm_ubus_config()` 后 RQ windows 恢复 |
| `port/owrt-test/logs/p139probe-ubusrestore-run.txt` | 32265 | `a65bbe243533a92d5a0b6ec4ed1c8f3a5deea1e4f3a5af82dfb4e8f12e0fa312` | ubusrestore 上板日志 |

关键代码基线：`port/xrdp/xrdp_m3_probe_main.c`（带 p140 `skip_ubus_reconfig` 与 P140 windows 检查）、`port/support/bcm_ubus_credits.c`、`port/rdpa-core/rdp_subsystem/rdp_drv_rnr.c`、`port/rdpa-core/rdp_subsystem/data_path_init.c`、`port/rdpa-core/rdp_subsystem/XRDP_AG.h`、`port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c`。

## 1. EC arbiter FIFO 语义、寄存器与 data1/data2 编码

### 1.1 寄存器映射（事实，`XRDP_AG.h:16044-16092`、`XRDP_AG.h:5203-5426`）

RNR_QUAD（EC arbiter，quad0 物理基址 `0x82288000`，共 4 个 quad）调试区：

| 偏移 | 名称 | 位域/含义 |
|---|---|---|
| `0x500` | `DMA_ARB_CFG` | 仲裁配置；p139 后 probe/stock 均读回 `0x20`（stage2 前为 `0x80`） |
| `0x560` | `BKPT` | breakpoint 观察点；p139 后 probe/stock 均 `0x3`（stage2 前 `0`） |
| `0x570` | `POWERSAVE` | 省电阈值；p139 后 probe/stock 均 `0xc8`（stage2 前 `0`） |
| `0x600` | `DEBUG_FIFO_CONFIG` | bit0=PSRAM_HDR_SW_RST，bit1=PSRAM_DATA_SW_RST，bit2=DDR_HDR_SW_RST；SW_RD_ADDR 字段在 bits8/12/16（各 4b） |
| `0x604` | `PSRAM_HDR_FIFO_STATUS` | bit0 FULL，bit1 EMPTY，bit2 ALMOST；PUSH[8:4]（mask `0x1f0`），POP[16:12]（`0x1f000`），USED_WORDS[24:20]（`0x01f00000`） |
| `0x608` | `PSRAM_DATA_FIFO_STATUS` | 同上 |
| `0x60c` | `DDR_HDR_FIFO_STATUS` | 同上 |
| `0x610` | `DDR_DATA_FIFO_STATUS` | WR_CNTR[12:4]（`0x1ff0`），RD_CNTR[24:16]（`0x01ff0000`） |
| `0x614` | `DDR_DATA_FIFO_STATUS2` | READ_ADDR[7:0]（`0xff`），USED_WORDS[16:8]（`0x1ff00`） |
| `0x620/624` | `PSRAM_HDR_FIFO_DATA1/2` | 纯 32-bit raw payload（mask `0xffffffff`，**无字段文档**） |
| `0x628/62c` | `PSRAM_DATA_FIFO_DATA1/2` | 同上 |
| `0x630/634` | `DDR_HDR_FIFO_DATA1/2` | 同上；由 `DEBUG_FIFO_CONFIG.SW_RD_ADDR` 选中的 FIFO 存储字，不是 FIFO 头/未决请求的可靠快照 |
| `0x800` | `EXT_FLOWCTRL_CONFIG_TOKEN_VAL[36]` | 外部流控 token 配置（data_path_init/CFE 写入；probe/stock 实测逐字一致） |
| `0xa00` | `PSRAM_UBUS_DECODE` | 结构：ctrl@+0（`a00`），cache@+4，reserved@+8，window[k] 从 `a10` 起每窗 3 字（base/remap/attr）；PSRAM 不用 UBUS window，实测全 0 |
| `0xa40` | `DDR_UBUS_DECODE` | 同上；window0 从 `a50` 起、window1 从 `a5c` 起（见 1.3） |

### 1.2 四个 FIFO 的角色与数据来源

- 事实：`RNR_QUAD` 是 Runner 内部的 EC arbiter（copy/DMA engine），四个 FIFO 分别是 PSRAM/DDR 的 header 和 data 请求队列；`0x604/608/60c/610` 的 PUSH/POP 计数在 stock 有流量后持续增长并回到 empty。
- 事实：p139 stock 有流量时四 FIFO 均排空：`0x608=0x4042`（push4/pop4，empty）、`0x60c=0x1012`（push1/pop1，empty）、`0x610=0x00480482`（wr72/rd72，empty）、`0x614=0x48`（read_addr=72，used=0）。p138 stock 空闲时四 FIFO 也全 empty（`0x608=0x9092`，push9/pop9；`0x610=0x016f16f2`，wr=rd=367）。
- 事实：probe 旧 boot 冻结态：`0x604=2`（PSRAM_HDR empty）、`0x608=2`（PSRAM_DATA empty）、`0x60c=0x00300030`（FULL/EMPTY=0，push3/pop0/used3）、`0x610=0x00050060`（wr6/rd5）、`0x614=0x105`（read_addr=5/used1）、`0x630=0x08007274`、`0x634=0x00018041`。p138 静默重采（t+~10min）完全不变，说明是静止残留，不是持续流量。
- **关键区分**：这里的 `0x60c/0x610` 是 **RNR_QUAD 内部 EC arbiter 的 DDR FIFO**；t13 上下文里的 `R11=0x1480|(0x13f0<<16)` 指的是 QM/RNR 侧的 **PDFIFO(0x1480) + credit 表(0x13f0)**，是另一套队列，不能混为同一个 FIFO。

### 1.3 `ddr_hdr` 残留与 `data1/data2` 编码结论

- `0x630/634` 是 raw debug data（`XRDP_AG.h:5418-5426` 只有 DATA 32-bit 单一字段，mask `0xffffffff`，无子字段定义）。由于 `SW_RD_ADDR=0`，它反映 FIFO 存储槽 0 的内容，**pop 不会清零存储**：stock 空闲时 `630/634=0/0`，有流量后即使 FIFO empty 仍保留 `08007274/00818041`。因此不能用它单独证明“有未决请求”。
- 实测值：probe 旧 boot `data1=0x08007274, data2=0x00018041`；stock 有流量 `data1=0x08007274, data2=0x00818041`；两者仅 `data2` bit23 不同（probe 0，stock 1）。`data1` 在两栈完全相同，说明不是随机噪声，但 AG 文档未给编码，**不能仅凭现有证据断言它是请求地址/长度/端口字段**。bit23 更像是某个 header 属性位（coherent/cache/流向等候选），属**猜测**，需 RNR 微码/寄存器字段文档或 stock 同点反汇编才能定论。
- **归属**：`ddr_hdr` 残留的 3 条是 RNR_QUAD 已 push、尚未被 UBUS 完成/未 pop 的内部 DMA header；`0x610` 的 wr=6/rd=5 表明 DDR_DATA FIFO 还在等第 6 个 data word 配齐/被消费。它们与 q268 PDFIFO 的两个 pending PD（serial 37/36，60B/78B，PSRAM buffer 0x15/0x16）分属不同层。

## 2. t13 的 D94→E5C(D3) 路径与 DMA 读对象

### 2.1 t13 固件路径（事实，`port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c:940-960`）

- t13 上下文（pre-enable 真值）：`R11=0x13F01480`、`R12=0`、`R14=0x13D00400`、`R16=0x0D940000`；其中 R16 高位是入口 PC `0xD94`（image1 代码地址）。
- t13 主循环：唤醒/检查后进入 `0xE30` 段：
  - `0xE30` `B0904004`：`R9=0x400`（CPU_RX_SCRATCHPAD，基址 `image1+0x400`，512B=64×8B）
  - `0xE3C` `B1116784`：`R1=0x1678`（`IMAGE_1_CPU_RX_COPY_LOCAL_SCRATCH_ADDRESS`，`rdd_runner_defs_auto.h:433`，8B）
  - `0xE50` `06220396`：条件分支到 `0xE58`（stock trace 正常路径跳过 `0xE54`）
  - `0xE54` `8294A020`：以 R9=0x400 为基址的表/IO 读取
  - `0xE5C` `D3142107`：全 fw 仅 5 条 `D3` 之一（`0x75C/0x7A0/0x97C/0xE5C/0x17D4`），**阻塞式 DMA/内存读指令**；stock trace 在 `D3` 处产生 scheduler `DMA RD` 事件，完成后恢复 PC=`0xE68`（`E5C+0xC`，中间 `E60/E64` 为 NOP/延迟槽）
  - `0xE68` `82852020`：DMA 完成后的正常恢复点（p135 stock 8 周期中每次 `DMA RD` 后都到 E68；E68 只能顺序执行到）
- t13 其他等待点：blockA（`0x1064`）等待 `0x13f0` credit/PDFIFO 条件，失败回 `0x1078`→`WAIT`→`0x1064`；blockB（`0x10D8`）与主 wait `0x110C`→`0xD94`。t13 本身**没有** ring/feed 指针；它只持有 R11（0x1480/0x13f0）和 R14（0x400/0x13d0）四表。

### 2.2 D3 到底读 DDR 还是 PSRAM？地址从哪来？

- **事实**：D3 前的基址寄存器都指向 RNR 本地表/scratch（`0x75C` 前 R10=0x1700；`0x17D4` 前 R1=0x1A80；`0xE5C` 前 R1=0x1678），这些不是 DDR/PSRAM 物理地址，而是**描述符/本地 scratch 表的偏移**；真正的 DMA 目标地址必须由表内容/操作数决定。
- **事实**：image1 无 RNR ISA/汇编器/模拟器/微码 C 源，`D3` 的精确地址生成不可静态解出；现有证据只能确定“D3 触发 `DMA RD` 调度事件并阻塞直到完成”。
- **推断（强）**：`0xE5C` 读操作对象是 Runner 通过 UBUS 访问的外部内存（DDR/FPM 或 PSRAM），且 **DDR/FPM 方向需要 RQ0..3 UBUS master decode window 译码**；stage2 复位后 RQ0..3 windows 全 0，正好使这一类访问无法完成。PSRAM 本地端口是否受影响仍待 p140 验证（QUAD `PSRAM_UBUS_DECODE` 在 stock/probe 都全 0，PSRAM 不走该 UBUS window）。
- 仍存的一个细节：旧 p139 probe（RQ0 windows 已为 0）仍完成了前 2 次 `D94→DMA RD→E68` 并消费 2 个 PD，第 3 次开始无 `DMA RD`。可能解释：(a) 前 2 次是复位前已在途/已缓存的请求或本地路径；(b) t13 某些读路径走其他未复位 master；(c) 第 3 次才进入需要 RQ window 的地址。此细节不推翻根因（见 3 的直接 before/after 证据），但需 p140 正常 trace 与 per-stage dump 确认。

## 3. 为什么第 3 次 D94 后挂起，且 `ddr_hdr` 有 3 笔残留

### 3.1 已实锤的根因链（事实）

1. **stock 顺序**：boot 时 `bcm_support_probe` 的 `bcm_gbpm_init()` 调 `bcm_ubus_config()`（`port/support/bcm_gbpm.c:411-471`，`:450`；`bcm_ubus_credits.c:224-257`），把 17 个 UBUS master（含 RQ0..RQ3）的 WIN0/WIN1 decode windows 写好；stock 的 XRDP 数据面在 boot 阶段完成电源/复位后不再对 RC_QUAD0..3 做 SR 复位，所以 windows 保留。
2. **probe 冷启 stage2 前**：实测 RQ0..RQ3 四个 master 的 `0x610..0x62c` 全已配置且与 stock 逐字一致：`610=00000000 614=00000000 618=000a1e02 61c=00380000 620=00380000 624=00021b02`（EEPROM/CFE 或 boot bcm_ubus_config 写入）。日志 `p139-probe-before-stage2-rq.txt:153-176`、`p139probe-pre-quad-run.txt:152-166`。
3. **probe 自己的 `xrdp_power_reset()`**（`xrdp_m3_probe_main.c:1578-1624`）对 `xrdp_pmb_devs[]`（`:1057`，含 `PMB_ADDR_XRDP_RC_QUAD0..3`）执行 BPCM 上电 + `bpcm_sr_clear()`（`:1598-1602`）+ `bpcm_sr_release()`（`:1609-1613`）。**SR 软复位把 RQ0..RQ3 的 UBUS master 配置寄存器清零**。
   - 直接实验（同一个冷启 boot）：仅加载冻结 p138 `xrdp_m3_probe.ko stage=2 enable_writes=1`（只调 `xrdp_power_reset`，不调 `data_path_init`），随后 RQ0..RQ3 `0x610..0x62c` **全部变为 0**：`p139-probe-after-stage2-rq.txt:153-177`、`p139probe-post2-quad-cat.txt:161-185`。
4. **data_path_init 不补 RQ windows**：`data_path_init()` 只在 RNR_QUAD 内部调用 `drv_rnr_quad_ubus_decode_wnd_cfg()` 配自己的 EC 内部窗口（`data_path_init.c:2533` WIN0、`:2547` WIN1；`rdp_drv_rnr.c:624-652`，`reg_idx=win*3+4`，DDR decode 块从 `0xa40` 起 → WIN0 base/remap/attr 在 `0xa50/a54/a58`，WIN1 在 `0xa5c/a60/a64`；实测 `a58=000a1e02`、`a5c=00380000`、`a60=00380000`、`a64=00021b02`，与 stock 完全一致）。但 **RQ0..3 主端口 windows 不在 data_path_init 内重建**；stage3 只补写 token20=1（`xrdp_m3_probe_main.c:1623`）和 `RQ0 token1=8`（`:8499`），不写 windows。
5. **旧 probe stage3+流量后**（`p139-probe-quad-ubus.txt:152-155`）RQ0 windows 仍全 0，而 QUAD 内部 `a58..a64` 正确、BIU 正确；同时 t13 只完成 2 个 loop，`ddr_hdr` 留下 push3/pop0，q268 PDFIFO 满 2 槽，credit 冻结在 20。
6. **恢复实验**：`ubusrestore.ko`（sha256 `2819a45176bf46652e036d90640e570132f52293aa435dbd4622148003a317a5`，40976B）调用 exported `bcm_ubus_config()`，立即把 RQ0..RQ3 `0x610..0x62c` 恢复成与非复位态/stock 完全一致（`p139-probe-after-ubusrestore-rq.txt`，sha `33beb9da…`）。

### 3.2 因果解释（事实 + 推断边界）

- **已证事实**：stage2/3 的 `xrdp_power_reset()` 后 RQ0..3 windows 为 0；stock/冷启 probe 复位前均正确；重调 `bcm_ubus_config()` 可恢复。
- **强推断**：`t13` 在 D3 做的 DMA RD 需要 RNR-quad 的 UBUS master 正常译码 DDR/FPM；windows=0 使 EC arbiter 发出的 DMA 请求无法完成/不被上游接受，于是：`ddr_hdr` push=3、pop=0 残留（请求进入了 FIFO 但没有完成后的 pop），`ddr_data` wr=6/rd=5 卡在等最后一个 data beat；t13 等 D3 完成（ blockage 在 `E5C`），不再进入下一轮 `D94`，也不产生新的 scheduler `DMA RD`/`E68` 事件；q268 PDFIFO 2 槽满、credit 表 0x13f4 停在 20，都是下游停摆效应。
- **不是 EC FIFO 自身损坏的证据**：QUAD `0x600=0`（没有 SW reset 标志）、`0x604/608` PSRAM FIFO empty、`0xa00/a40` 内部 decode 正确、BIU 0x810a0000 配置与 stock 完全一致（`08081010/00000808`, `01000100/04001000`, `04040101/00000302`, `00232247` 均相同）、token[0..35] 与 stock 一致。p138 静默重采 10 分钟无状态变化也符合“复位后无请求能完成”的静止挂起，而不是 FIFO 逻辑自身乱序。
- **次要保留**：(a) 旧 boot 前 2 次 D3 成功的原因未完全解释（见 2.2）；(b) `0x630/634` 的 data2 bit23 差异原因未定；(c) 是否所有 DDR/FPM 请求都走 RQ0..3 或部分走 RQ1/RQ2/RQ3 尚未逐 master 验证（但 p139 实测四个 windows 都清零）。这些不影响“重调 bcm_ubus_config”作为最小修复的优先级。

## 4. 最小验证实验与探针改动（按优先级）

### P0（最高优先，已由 wired/p140 实现，直接板测闭环）

- **改动**：在 `port/xrdp/xrdp_m3_probe_main.c` 的 `run_stage3()` 中，`xrdp_power_reset(false)` 之后、`remap_ru_blocks_m2()`/`data_path_init()` 之前调用已导出的 `bcm_ubus_config()`。当前源码已有 `skip_ubus_reconfig` 开关（`:248-250`）和 P140 windows 检查（`:6385-6410`，在 `:8456-8463` 打印 `pre-ubus-reconfig`/`post-ubus-reconfig`）。`bcm_ubus_config` 在 `port/support/Module.symvers:49` 已 `EXPORT_SYMBOL`。
- **最小独立验证（无需重编 xrdp_m3_probe，若 stage2 单独执行）**：`insmod /tmp/ubusrestore.ko` 已证明恢复有效；但注意 stage3 自身还会再次 `xrdp_power_reset` 把窗口清零，所以 **ubusrestore 必须在 stage3 的 power_reset 之后调用**，否则会被覆盖。若不想重编，可把 stage3 拆成“先 stage2/reset，再加载 ubusrestore 恢复，再 step=5/只做 data_path_init 的 stage”，但当前探针无此 stage，推荐直接采用 p140 的 `bcm_ubus_config()` 调用。
- **可板测判据**：
  1. 日志出现 `P140 post-ubus-reconfig RQ0..3 ... stock_match=1`（四个 RQ 均 `00000000 00000000 000a1e02 00380000 / 00380000 00021b02`）。
  2. `early_trace`（任务13）应看到 ≥3 次 `DMA RD` + `E68`，t13 的 `D94→E68` 循环不再卡在第 3 次；`q268 PDFIFO` 从 `0x901`（WR1/RD9）继续消费，DQM popped 持续增长，q268 total/dqm 前进。
  3. 若发 ARP 流量：PDFIFO pending 不再冻结 2 槽，`0x13f4` credit 从 20 增长；QUAD `ddr_hdr 0x60c` push/pop 增长且 USED 回 0，`0x610` wr/rd 增长，`0x604/608` PSRAM FIFO 正常流动。
- **A/B 对照**：`insmod xrdp_m3_probe.ko stage=3 ... skip_ubus_reconfig=1`（保持旧行为，不调 `bcm_ubus_config`）应复现原挂起；`skip_ubus_reconfig=0`（默认）应修复。这能排除其他变量。

### P1（若 P0 后仍卡在 D3，或需定位前 2 次成功原因）

- 在 stage3 各子步（`stage3-entry`→`post-power-reset`→`pre-ubus-reconfig`→`post-ubus-reconfig`→`post-remap`→`post-data_path_init`→`post-clock-gates`→`stage3-complete`）用现有 `xrdp_m3_p139_rq0_probe`/`xrdp_m3_p140_rq_windows` 只读 dump RQ0..3 与 QUAD，确认清零精确发生在 `xrdp_power_reset`，不是 `remap_ru_blocks_m2` 或 `clock_gates`。
- 若 P0 恢复窗口后仍不流动，再单独测试 EC FIFO soft reset（**次要假设，勿先做**）：在恢复窗口后通过 `exp_mode=4`（QUAD `0x600` bit2 DDR_HDR_SW_RST）或 bit0/bit1（PSRAM）做一次只读前后对比；参考 `port/xrdp/analysis/quad-dma-stall.md` 的 exp_mode 4/5 设计。FIFO 软件复位自身不会恢复 RQ 窗口，必须先做 P0。
- 若只想最小化副作用、不想重跑整个 `bcm_ubus_config()`（它会重写 token1 credits 和 BIU），可改为只调用 `ubus_master_decode_wnd_cfg()`（`bcm_ubus_credits.c:106-144` 已导出）对 `MST_PORT_NODE_RQ0..RQ3` 写 WIN0（phys=0,pow2=30,PID_B53,coherent=1）和 WIN1（phys=FPM 0x38000000,pow2=27,PID_B53,cache=0）；但 `bcm_ubus_config()` 是 stock 同源路径且已经 ubusrestore 实测有效，优先用它。

### P2（证据补强，优先级最低）

- 用 `quadpeek` 只读对比修复后/修复前 `QUAD 0x60c/610/614` 与 `RQ0..3 0x610..0x62c` 的同一次运行快照，验证 `ddr_hdr` 3 条残留随窗口恢复而消失。
- 如需解释 `0x630/634` 语义，需要拿到 RNR EC arbiter 微码/寄存器详细 RDB（当前 vendor AG 只暴露 raw data）；不建议在本轮上板继续投入。

## 5. 一句话结论

**probe 在 boot 已配好 RQ0..3 UBUS master decode windows 之后又执行了 stage2/3 的 `xrdp_power_reset()`；SR 软复位清零 RQ0..3 的 `0x610..0x62f`，而 `data_path_init()` 只重建 RNR_QUAD 内部 EC decode 窗口（`0xa50..0xa64`），不重建 RQ master 窗口，导致 t13 的 D3 DMA RD 无法经 UBUS 完成，`ddr_hdr` 3 条不 pop、q268/t13 停摆；在 `xrdp_power_reset()` 后补调 `bcm_ubus_config()`（p140）是最小修复，ubusrestore 实测已能把四个 RQ windows 恢复成 stock 值。**

## 6. 追加：p140 闭环验证（task-115，2026-12-26 15:48）

### 6.1 实测证据（事实）

- 产物与证据：`port/owrt-test/k618p140.elf` sha256 `e7ff4c9101fbfb59fd3f7bf6bdac484f9e69b9b3f8fef0ceb15eb2ca98be16d2`；`port/xrdp/xrdp_m3_probe.ko` sha256 `6043cb92a2bbbab20e9051be8dfa23c9afb09427472f02154f884fd788688395`；`port/owrt-test/logs/p140-dmesg.txt` sha256 `5f2e03368eb6c2c8d70c64b5858de41abdddb2c9a9eeb1bc3f912b7410b83240`；`p140-summary.txt` sha256 `a5de4a283b2af08a408dc5a790d3b36eb1ac713dc8d305c695468d9959bbf3a5`；`p140-insmod-console.txt` sha256 `3daf808afaa4bb3a5f54cf4facec7fe5823f6b1e39f20758da3decedbbc5f634`；`p140-pre-quad.txt` sha256 `84b2fb6c4d2fa4e1db13bed1515afff17b4a78ec94d95e1ecb41805c124d9e49`；`p140-cap-report.txt` sha256 `de570a7ebd836a15f16954dd2af0779a2cd114bccb99bcdcdc2f67e1f412f076`。
- 复位前后（`p140-dmesg.txt:80,109-119,149,223,265`；`p140-insmod-console.txt:111-119`）：stage3-entry 与 pre-stage3 `p140-pre-quad.txt` 时 RQ0..3 windows 为 stock 值；`xrdp_power_reset()` 后 pre-ubus-reconfig（418.209..418.269s）四 RQ `0x610..0x627` 全 0、`stock_match=0`；p140 在 reset 后重调 `bcm_ubus_config()`（`xrdp_m3_probe_main.c:8414-8456`，`skip_ubus_reconfig=0`），post-ubus-reconfig（418.299..418.359s）四 RQ 恢复 `win0=00000000/00000000/000a1e02`、`win1=00380000/00380000/00021b02`，`stock_match=1`，且 post-remap/post-data_path_init/post-clock-gates/stage3-complete 全程保持。
- 修复后 EC FIFO 状态（`p140-dmesg.txt:4,40-41`，t=447.594s p139_dump）：`QUAD0 604=2 608=2 60c=2 610=0x00a70a72 614=0xa7`（此时 ddr_data 已有流量 wr=167 rd=167）；`psram_hdr empty push=0 pop=0 used=0`、`psram_data empty push=0 pop=0 used=0`、`ddr_hdr empty push=0 pop=0 used=0 data1=0 data2=0`、`ddr_data empty wr=167 rd=167`、`status2 rd_addr=167 used_words=0`、`630/634=0/0`。与 p138/p139 停摆态 `ddr_hdr push=3 pop=0 used=3、ddr_data wr=6 rd=5 used=1` 形成直接对照。
- t13 连续性与业务面：early trace 128 槽 32 个完整周期 `FW acc=0x2 → D94 → ev3 pc=0x1000 acc=0x400(DMA RD) → E68`（`p140-dmesg.txt:265-394`）；q268 `pdfifo 0x909 wr=rd=9`、upd8 `0x603`、DQM `pushed=popped`（post-lport 21/21、timer 443/443，`p140-dmesg.txt:95,482-483`）；VIQ28 credit=418 与 RNR1 `0x13f4=418`、`0x13f8` low16=402 match=1；RX#32/64、ARP/ICMP reply、tx 12/12 出线（`p140-cap-report.txt`）。

### 6.2 判读（更新 §1/§3/§4）

1. **根因已实测闭环**：`xrdp_power_reset()` 对 RC_QUAD0..3 的 SR 软复位清除了 RQ0..3 UBUS master decode windows（`0x610..0x627`；同时 RQ0 token1 8→4），使 t13 的 D3 DMA RD 无法经 UBUS 译码/完成；此前看到的 `ddr_hdr` 3 条残留与 t13 停摆是该故障的下游表象，不是 EC arbiter FIFO 或 PSRAM 本身损坏。reset 后补 `bcm_ubus_config()` 即恢复，p140 已用 pre/post `stock_match`、连续 trace、FIFO 清空与业务出线四重验证。
2. **原语义保留**：`0xE5C D3142107`=D3 阻塞式 DMA/内存读、`0xE68=82852020`=DMA 完成恢复 PC 的判读不变，且被 p140 连续 32 周期 `D94→DMA RD→E68` 直接证明；`0x630/634` 仍是 debug tap，p140 全空时回到 0，进一步支持“仅最近 FIFO 槽内容、pop 不清”判读。
3. **§1.3/§3.2 的 data1/data2 与 core2 归属**：p140 不再出现未决 3 笔，说明停摆期的 `data1=08007274/data2=00018041` 不能单独当作“未决请求头”解码；其归属/bit23 差异随故障消失，无需再投入。
4. **§4 实验更新**：P0（`bcm_ubus_config()` after power_reset）已闭环，P1 的“恢复后仍卡”分支未发生，P2 的 EC FIFO soft reset/重配窗口实验未执行且不再需要；保留 `skip_ubus_reconfig=1` 作为 A/B 复现开关。p140 使用完整 `bcm_ubus_config()` 同时重建了 RQ0..3 windows/tokens（与 BIU/FPM remap），未见副作用。



### 6.3 追加：p141 A/B 对照（skip_ubus_reconfig=1，2026-12-26 16:10）

- 证据：同 p140 镜像/模块（`k618p140.elf` sha `e7ff4c91…`、`xrdp_m3_probe.ko` sha `6043cb92…`）；p141 仅设 `skip_ubus_reconfig=1`，日志 `p141-summary.txt` sha `e9c130504c6bdc97e0fea7dc5f794cefff87b074ea18087e3cff0a8e7df1cd0b`、`p141-dmesg.txt` sha `c83fbb8f41b545fe552f7acdf472977304b6aa51855ec5e70011acd3c5851486`、`p141-cap-report.txt` sha `63431ad05683269ee8d4cedc48cbea358ae0959146c9089b0359b5e6401c2f8a`。
- 窗口状态（事实）：stage3-entry `stock_match=1`；`xrdp_power_reset()` 后清零；p141 不再调用 `bcm_ubus_config()`，pre-ubus-reconfig→post-remap→post-data_path_init→post-clock-gates→stage3-complete 四 RQ `0x610..0x62f` 全程为 0（RQ0 `0x600..0x60f=00000004 00000000 deafdeaf deafdeaf`）；data_path_init rc=0、LPORT rc=0。
- 行为：q268 `pdfifo=0x00000008`（wr=8/rd=0）、DQM `pushed=205 popped=8 queued=197`、upd8 `0x0c06`（6/6）、`copy_pd[2]/[3] valid=1`（serial 37/38，plen 60，bn0 0x16/0x17）、host 0 回复；与 p140 恢复窗口后的 `pdfifo=0x909`、DQM 443/443、copy_pd valid=0、host 正常回复形成 A/B。
- trace 注意：p141 `wakeup_log=0`（默认）抑制 scheduler ev3，故 early trace 只有 6 条 task13 ev=1（**4×D94 + 2×E68**，128 槽中 ff=122），不能单独据此断言 DMA RD 事件未发生；主证为 q268 `0x8`/DQM `205/8`/`copy_pd valid=1` 冻结。p140 则在 `wakeup_log=1` 下看到 32 个完整周期且每周期含 ev3 `pc=0x1000 acc=0x400`（DMA RD）。
- 结论：p141 证明仅保留 power_reset 清零后的 RQ0..3 windows（跳过唯一修复 `bcm_ubus_config()`）即可精确复现停摆；因此 §6 的“RQ0..3 decode windows 被 SR 清零导致 D3 DMA RD 无译码”根因与 p140 修复是必要且充分的。§6.1 中“p140 修复后四只 EC FIFO 全空”的结论仍成立（p141 未复测 EC FIFO；其停摆态 q268/DQM/copy_pd 与 p138 一致）。原 D3/E68 语义保持不变。

（说明：本报告仅写入 `port/xrdp/analysis/ec-arbiter-ddr.md`，未改任何源码/ko，未触碰板卡、串口、TFTP。）
