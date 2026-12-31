# stock BDMF/RNR 诊断计划：`misc sramr` 重复 pattern 与安全实验（task-62）

> 范围：BGW320-505 / BCM96858（BCM6858，runner 1 上 image_1 承载 M3 有线 XRDP 数据面；runner 2 上 image_2 承载 TX）的 stock 6.18.69 `rdpa_core_probe`。
> 方式：只读源码/二进制/已有日志；未上板、未运行任何写命令、未改源码。
> 结论分级：**【事实】**=源码/反汇编/日志直接可见；**【推断】**=由多条事实支撑但无 ISA/硬件手册直接确认；**【未决】**=需上板或重建验证。
> 时间：2026-12-24 晚。本文件是 task-62 交付物，只允许写本文件。

## 0. 结论先行（TL;DR）

1. **`misc sramr 1 0x18680` 的地址换算没有错。** `rdp_runner_core_addr[1]=RNR_MEM[1]=0x82220000`；`0x82220000+0x18680=0x82238680=RNR_CNTXT[1]+0x680`，正是 image_1 线程 13（`CPU_RX_COPY`）的 32-word context 起点；线程 14（`CPU_RX_COPY_UPDATE_FIFO`）在 `+0x700`。
2. **重复 16B pattern 不是驱动没写 context，也不是 `sramr` 参数错位。** p113 的调试打印在 `rdp_block_enable()` **之前**读 core2 context，得到真实且与 image_2 thread0 配置逐字吻合（按 32 位 byte-swap）的值；pre-enable 读 instruction memory 也与固件数组一致。说明驱动写 context 正常、ioremap 映射正常。
3. **根因（高置信推断）：post-enable CPU 不再能从 RNR_CNTXT/RNR_INST 读到写入值。** RNR `CFG_GLOBAL_CTRL.EN` 字段文档明确写“reset runner pipe is halted 时，instruction memory 和 context memory 可由 CPU 访问”；stock 启动到 shell 时 `rdp_block_enable()` 已把 core 0..2 的 EN 置 1，此后通过 CPU 地址读 context/instruction 只得到固定 pattern（或固定总线值），**不能反映 t13/t14 真实寄存器**。p86 之前基于该窗口做的 t13/t14 上下文对比应作废。
4. **正确上下文读法：** 只能 (a) 在自定义构建/维护窗口里、`rdp_block_enable()` **之前** dump `RU_BLK(RNR_CNTXT).addr[core]`；或 (b) 用芯片级 halt/reset 保持 EN=0 后读。stock 运行时没有安全的 shell 路径读取真实 context；`driver/rnr_cntxt get mem_entry` 走同一 VA，预期也返回 pattern，可用来确认但不能当根因证据。
5. **数据表不受该限制。** RNR_MEM 数据区（偏移 `< 0x10000`，如 `0x13f0/0x1480/0x16c0/0x400/0x13d0/0x15e0`）在 stock 运行时可读且是动态值，可用 `misc sramr`、`driver/rdd ptl/pte` 安全观察；RNR 寄存器区用 `driver/rnr get`（只读）。
6. **`misc mr 0x82238680` 会 Oops，已由反汇编确认原因：** `misc_read_memory_command` 把参数直接当 kernel 虚拟地址解引用，物理地址 0x82238680 不是有效 kernel VA，必然 synchronous external abort；禁止再用 `misc mr/mw` 读物理地址。
7. **最优先上板动作：** 在 stock 和 probe 上用只读命令同步抓 `0x13f0/0x1480/0x16c0/0x15e0/0x400`、`driver/qm get q_context 268` + `total_valid_cnt/dqm_valid_cnt/is_queue_* 268`、`driver/dqm get num_pushed/num_popped/tokens_used`、`driver/rnr get rnr_enable/cfg_pc_sts 1`、`driver/cpur sar`，再在自定义构建里于 enable 前打印 core1 的 t13/t14 context，才能把“t13/t14 是否曾运行”与“PDFIFO/UPDATE FIFO 冻结”闭环。

## 1. 对象、产物与证据哈希

### 1.1 stock 模块与调试版区分

- **当前 build_dir 里的模块不是纯净 stock，已带 `bgw-rnr` 调试打印**：
  - 路径：`immortalwrt/build_dir/target-aarch64_cortex-a53_musl/root-bcm6858/lib/modules/6.18.69/rdpa_core_probe.ko`
  - 大小：4,466,984 B；sha256：`375bbed7267e0a8bb788b1ede7e721cb8545f013c84bee864ecb89765bd2722d`（build_dir 内各副本相同）
  - 模块 strings 含 9 条 `bgw-rnr: ...` 打印（`pre-enable core2 ctx...`、`post-load core2 inst...`、`g6/g7 set/GET...`、`init chain ...`），**不含** `bgw-txd` 字符串。
  - p113/p114 ELF 内嵌模块也含 `pre-enable core2` 字符串；p114 运行时 `lsmod` 的 `rdpa_core_probe` size=5,746,688（该数值是模块加载后的内存占用，不是 .ko 文件大小），说明 p114 加载的是带 `bgw-rnr` 补丁的 stock 模块（p114 已修到能进 shell；p113 在 `system_post_init_ex` 崩，见 §1.3）。
- **本地全量重建调试版（不在板上）**：`port/rdpa-core/rdpa_core_probe.ko`，15,508,080 B，sha256 `2ebcd41921d50a0176c6bce8133cfae97825c4b415d5217d6e07ad40e2868ede`。
- **stock 基线 hash 说明：** 现有 p112 日志来自 6.18.69 全量栈；但当前可反汇编的 4,466,984 B 模块已经带 `bgw-rnr` 打印，本文反汇编地址均基于该 hash `375bbed7...`，与 p113/p114 二进制一致。若需要纯净 stock（无 patch）的反汇编，需另找未打补丁的 .ko 并重新核对地址。

### 1.2 证据文件 sha256

| 文件 | sha256 | 说明 |
|---|---|---|
| `port/owrt-test/k618p114stock.elf` | `cf8e71218a576e9cae2a919887c83ec990f0e6468006a945aec19ac40e3a9914` | p114 stock 镜像（含 bgw-rnr 调试模块） |
| `port/owrt-test/logs/board-p113stock.log` | `ab2761ebdc8fc1980b07d49de5f05a2dbed53d6ace4319f5a74a4621ae16a50b` | p113 带 bgw-rnr 调试的 stock 启动日志；含 pre-enable core2 真值 + post-init 崩 |
| `port/owrt-test/logs/p114-rnr1-t0-console.txt` | `474b388bca8e79d7801cac364c1450485f7be713c382b19eb8dd7bc25c3ea771` | p114 shell：`misc sramr 1 0x18000 128` 输出 |
| `port/owrt-test/logs/p114-rnr1-t0-rawhead.txt` | `417620142d3c0096927216c5789e9ba90610da3d3a13b54affe7192f30324646` | p114 raw dump 头（bdmf hexdump 的 16B pattern） |
| `port/owrt-test/logs/p114-state.txt` | `43b2c2dad90ef581e7d07d5c88b6e55e452b5fb98fdba844026571a686f0984b` | p114 模块加载状态（rdpa_core_probe 5746688） |
| `port/owrt-test/logs/p114-setup.txt` | `378e85c9e84c43375419b0c736e56e2b7d4f2afa7244c62210e41bb0207504f0` | p114 启动/环境记录 |
| `port/owrt-test/logs/oracle-peek2.txt` | `973e7665eb762d5c9ee5b7f52f3de2d01eee28e13fc70765c9fdbe0fb834d882` | stock/probe 0x82238000 读窗口、ring、q268 对比 |
| `port/owrt-test/logs/oracle-peek2-context-cache.txt` | `9932c5507b7c9c0e821aaa32d979ab15afb72177da66bc70433d171522fc8189` | ioremap_cache/readl/readq 对比 |
| `port/owrt-test/logs/p86-peek2.txt` | `16dba8b869b84587ffe5be0258dc002f7566a35ada16eeca6aac790cd54366d7` | p86（M3）context 窗口/ring 读数 |
| `port/owrt-test/logs/board-p65oracle2.log` | `66e5adccf8b20cafa5a0213a0a7249dea8deb4ea2ba0525b1b4d84888d85e4cd` | stock oracle2 串口/启动日志 |
| `port/owrt-test/logs/p112-stock-pcsample-r1.txt` | `1ea4188a7a5ad94f79d19729990de3508a44c26bd343caecd6c1324f943a7478` | p112 stock pcsample（t3 97%，t13/t14=0） |
| `port/rdpa-core/rdp_subsystem/data_path_init.c` | `8d8f4c22e0afa116d3824fa4394b494d1b52f95c3f6c02789bf49405225cb147` | 调试打印、rdp_block_enable、QM group8 初始化 |
| `port/rdpa-core/rdp_subsystem/rdp_drv_rnr.c` | `283733cbd7d92eedde31c705673a28e51de02d400a8798194dea193f3a83e7c5` | rdp_runner_core_addr、rnr CLI |
| `port/rdpa-core/rdpa/misc_shell.c` | `535790f5112b96299cae3ba0f2739843c4190b327fb2289079efb93acd0458da` | sramr/sramw/mr/mw/wakeup |
| `port/rdpa-core/rdd/rdd_shell.c` | `36272c8beceacab35000296eea27e93d808f08f419fc32cdc2354e57276b6836` | rdd ptl/pte/intc 等 |
| `port/rdpa-core/rdp_subsystem/xrdp_drv_rnr_cntxt_ag.c` | `2b327ca8ef38c7f08b0a997d4807385d1ecc034ef8249a1c0547901b3030f00e` | rnr_cntxt get mem_entry |
| `port/rdpa-core/rdp_subsystem/XRDP_RNR_REGS_AG.c` | `fe4d1e5c165984154af55c45473674671651f0f1dd1baab4c819d0e8341a6c6d` | GLOBAL_CTRL.EN、CPU_WAKEUP、字段文档 |
| `port/rdpa-core/rdp_subsystem/XRDP_RNR_MEM_AG.c` | `cc22c2ca4b10ab75670a967ae2595f0b31c76e3000d1d01a30e2ad373bde6ecb` | RNR_MEM_ADDRS |
| `port/rdpa-core/rdpa/rdpa_system_ex.c` | `4d4368628484ba1ea1f771510d144bc1c5f60a4849cbb015f45d60566e4f44bd` | system_attr_clock_gate_write（p113 崩溃路径附近） |

### 1.3 p113 启动崩溃（与本次 context 问题无关，但必须区分）

- 【事实】`board-p113stock.log:946-982`：在 `_data_path_init#2518 End` 之后、系统 `system_post_init_ex` 中同步 external abort，PC `ag_drv_bbh_tx_common_configurations_clk_gate_cntrl_get+0x2c/0xd0`，LR `drv_bbh_tx_config_clock_autogate+0x4c/0x88`，调用栈 `system_attr_clock_gate_write+0x24/0x80` → `system_post_init_ex+0x84/0xf0` → `system_post_init+0x37c/0x980` → `bdmf_new_and_set` → `rdpa_init_system` → `init_module [bcm_enet_probe]`；`x0=ffff800082cd8000`。
- 【事实】该崩溃发生在 pre-enable context 打印之后，说明**不能**把 p113 的崩溃归因于 context 读取；它是调试版构建/system_post_init_ex 的问题。p114 修复后能进 shell 并运行 `misc sramr`。
- 【未决】p113 崩在 `drv_bbh_tx_config_clock_autogate` 的具体原因（调试补丁引起的初始化顺序/内存破坏，还是系统 post-init 固有竞态）未核；不影响本文 context 结论，但上板验证时优先使用已验证能到 shell 的 p114 构建。

## 2. `misc sramr 1 0x18680` 打开了什么地址

### 2.1 RNR 地址布局（16 个 runner 索引，实际只启用 core 0..2）

| 数组/块 | 源码位置 | core1 地址 | core2 地址 |
|---|---|---|---|
| `RNR_MEM_ADDRS[16]` | `XRDP_RNR_MEM_AG.c:144-162` | `0x82220000` | `0x82240000` |
| `RNR_INST_ADDRS[16]` | `XRDP_RNR_INST_AG.c:93-111` | `0x82230000` | `0x82250000` |
| `RNR_CNTXT_ADDRS[16]` | `XRDP_RNR_CNTXT_AG.c:93-111` | `0x82238000` | `0x82258000` |
| `RNR_REGS_ADDRS[16]` | `XRDP_RNR_REGS_AG.c:3032-3050` | `0x82281000` | `0x82282000` |

- 【事实】`data_path_init.c:105`：`#define RNR_LAST 2`；`rdp_block_enable()` 在 `data_path_init.c:2339-2340` 只对 `idx = 0..2` 调 `ag_drv_rnr_regs_rnr_enable_set(idx, 1)`；因此 image_0（core0/flow）、image_1（core1/M3 RX 路径）、image_2（core2/TX 路径）被使能。
- 【事实】`port/rdpa-core/rdp_subsystem/rdp_drv_rnr.c:73-82`：`rdp_runner_core_addr[i] = RU_BLK(RNR_MEM).addr[i] + RU_REG_OFFSET(RNR_MEM, HIGH)`（HIGH 偏移 0），所以 `rdp_runner_core_addr[1]=0x82220000`。stock 二进制 `drv_rnr_cores_addr_init`（@0x73f40）反汇编确认它从 `RNR_MEM_BLOCK+0x8`（`addr[0]` 指针）复制 `_num_of_cores` 个指针到 `.bss+0x10cca0` 的 `rdp_runner_core_addr`，与源码一致。
- 【事实】`misc sramr 1 0x18680` → `rdp_runner_core_addr[1] + 0x18680 = 0x82220000 + 0x18680 = 0x82238680`。
  - `RNR_MEM[1]` 数据区：`0x82220000..0x8222ffff`（偏移 0..0xffff）；
  - `RNR_INST[1]`（指令 RAM）：`RNR_MEM[1]+0x10000 = 0x82230000`；
  - `RNR_CNTXT[1]`（上下文 RAM）：`RNR_MEM[1]+0x18000 = 0x82238000`；
  - `0x82238680 = 0x82238000+0x680`；每线程 32 word=0x80 B，线程 13 的起始偏移 = 13×0x80 = 0x680，所以它确实是 **image_1 线程 13（CPU_RX_COPY）context 第 0 个 word**；线程 14 起始偏移 0x700，即 `sramr 1 0x18700`。
  - 注意：同一块 `RNR_CNTXT` 每 core 512 words = 0x800 B（`RU_REG_RAM_CNT(RNR_CNTXT, MEM_ENTRY)=0x1ff`，`XRDP_AG.h:15713-15718`；`mem_cntxt_byte_num=(0x1ff+1)*4=0x800`），恰好容纳 16 个线程 × 每线程 32 word；线程 13（偏移 0x680）与线程 14（偏移 0x700）都在该 0x800 范围内。

### 2.2 VA 与物理地址换算（修正 p113 地址解读）

- 【事实】p100 日志：`rnr_core1_mem phys=0x82220000 va=0xffff800084220000`。因此这次映射的 `VA - phys = 0xffff800002000000`（低 32 位差 0x02000000）。
- 【事实】p113 `board-p113stock.log:941`：`post-load core2 addr=ffff800084250000`；按上述偏移换算物理地址 = `0xffff800084250000 - 0xffff800002000000 = 0x82250000`，即 **`RNR_INST[2]`**（不是 `0x82500000`/index 12）。同理 core2 context `RU_BLK(RNR_CNTXT).addr[2]` 的 VA 为 `0xffff800084258000`，对应 phys `0x82258000`。
- 【推断】VA 偏移来自 stock/probe 上 `bcm_legacy_io_map.c:40-43` 的 ioremap 结果 + `bcm_ru_map.c:56-78` 的统一平移；具体 VA 在每次启动可能变化，但 `VA-phys` 是常数偏移，因此 `sramr` 走 `rdp_runner_core_addr`（已经加过映射偏移）是正确的，不需要手工用 `misc mr` 读物理地址。

### 2.3 `misc sramr`、`misc mr`、`driver/rdd pte` 的实际访问路径

- 【事实】`misc_shell.c:905-916`（`misc_sram_read_handler`）：
  - 参数：`core`（0..15）、`address`（hex，u32）、`size`（1..512）；
  - 地址：`(uint8_t *)(DEVICE_ADDRESS(rdp_runner_core_addr[core]) + addr)`；
  - 调 `bdmf_session_hexdump(session, start_addr, 0, size)` 直接读 mapped VA。
  - stock 二进制 `misc_sram_read_handler` @0x3de28 反汇编一致：读 `parm+0x28`(core)、`parm+0x88`(offset)、`parm+0xe8`(size)，取 `rdp_runner_core_addr[core]`，调用 `bdmf_session_hexdump`。
- 【事实】`misc_shell.c:427-431`（`misc_read_memory_command` / `misc mr`）：
  - `uint8_t *address = (uint8_t *)(uintptr_t)parm[0].value.unumber64;`
  - 直接 `read_mem(session, address, number_of_words, width, SRC_SHELL)`，**没有 ioremap、没有物理地址转换、没有 range check**。
  - stock 二进制 `misc_read_memory_command` @0x3ec00 / `misc_mr_cmd` @0x3ec6c 反汇编：取地址后直接 `ldr w24,[x22]`（或 `ldrh`/`ldrb`），确认是裸 kernel VA 解引用。
  - 因此 22:25 `misc mr 0x82238680` 把物理地址当 VA 解引用 → synchronous external abort/Oops/panic；**`misc mr`/`misc mw` 禁止用于物理地址**。
- 【事实】`driver/rdd pte`（`port/rdpa-core/rdd/rdd_shell.c:104-132`）与 `misc sramr` 一样经 `rdp_runner_core_addr` 或表注册地址访问 RNR_MEM；它读取的是表项语义值，比裸 `sramr` 更适合看 PD FIFO/UPDATE FIFO/credit table。

## 3. 重复 16B pattern 的事实链与结论

### 3.1 事实 A：`sramr` 映射正确，读取路径没有错位

- 【事实】p114 `p114-rnr1-t0-rawhead.txt`：`misc sramr 1 0x18000 128` 走 `bdmf_session_hexdump`，输出 0x18000..0x1807f 共 8 个 16B，全部是同一 pattern：
  `000002000000000882d2a08c00000200`（大端显示为 u32：`00020000 08000000 8ca0d282 00020000`）。
- 【事实】`oracle-peek2.txt`：stock p112/p114 与 p86（M3）从 phys `0x82238000` 用 ioremap / ioremap_cache / readl / readq / memcpy 读，结果一致；pscan 0x4000 B 只有 3 个 unique u32（`00020000`×2048、`08000000`×1024、`8ca0d282`×1024），仅 `+0x40`、`+0x330` 两个 16B block 例外；p86 仅 word1 为 `28010000`。
- 【事实】各 core 的 post-enable pattern 不同：core0 `ac2b0000 0020001e a02b0000 ac2b0000`；core2 `90240100 0101d204 0300f021 90240100`；core3 `d0001082 002d0000 52050000 d0001082`（`p86-peek2.txt:18-21`）。说明这是每 core 的固定读回值，不是简单的“未映射全 0”。
- 【事实】RNR_INST core1 post-enable 读回全 `000000fc`（`oracle-peek2.txt`），也不是指令数组内容。
- 【事实】与此相反，RNR_MEM 数据区（偏移 `<0x10000`）在运行时可读且动态：stock 的 `0x13f4/0x13f8` 随 VIQ28 credit 变化、`0x15f0/0x1678` 随流量变化（`stock-copycredit-traffic.txt`、`p112-img1-diff`）。所以不是整个 RNR 窗口都不能读，而是 **context/instruction RAM** 在运行后读不到真实值。

### 3.2 事实 B：`rdd_data_structures_init` 确实写 context，且 enable 前可读真实值

- 【事实】stock 二进制 `rdd_data_structures_init` @`0x4d6cc`（size 0x16e0）：
  - 从 `RNR_CNTXT_BLOCK.addr[core]` 取每 core context 基址，先用 `memcpy_fromio` 读 0x800 B 到 `local_regs`（`.bss` 临时区）；
  - 按 `rdd_init.c:440-590` 的 `image_1_context_set` 填值（t13 行 570-574，t14 行 577-579），然后调 `rdp_rnr_write_context`（二进制 @`0x74270`）；
  - `rdp_rnr_write_context` 每 32 word 跳过 word 3/7/11/15...（对应 `rdp_platform.c:106` 的 reg_id 空洞映射），其余字 `ldr w4,[x1]; rev32 x4,x4; str w4,[x0]`（大端写入）。
  - 同函数还有 image_2/image_0 分支（0x4deb4/0x4e8a4 处的 `bl rdp_rnr_write_context`）。
- 【事实】p113 `board-p113stock.log:941,944` 的 code（`data_path_init.c:2511-2517`）在 `rdp_block_enable()` **之前**打印：
  - `post-load core2 addr=ffff800084250000 rc=0/0 inst=06008006/000000fc fw=06800006/fc000000`；
  - `pre-enable core2 ctx[0..16]: 00000000 01010000 1b000000 00000000 c0230000 39000000 00000000 c0230000 00000000 00000000 0000e409 ...`。
- 【事实】解析这些值（考虑 `rdp_rnr_write_context` 做 rev32，CPU 读到的是 `bswap32(实际寄存器)`）：
  - image_2 thread0 是 `CPU_TX_UPDATE_FIFO_EGRESS`（`rdd_data_structures_auto.h` 中线程号 = 0；`image_2_context_set` 在 `rdd_init.c:720-773`）；
  - 其 `R16 = ADDRESS_OF(image_2, cpu_tx_update_fifo_wakeup_request)<<16 = 0x09e40000`（`rdd_runner_2_labels.h:12-13`）；CPU 读到 `ctx[10]=0x0000e409 = bswap32(0x09e40000)`；
  - `R12 = ((3<<4)+9)=0x39`（consumer thread=3；`rdd_init.c:751`）；CPU 读到 `ctx[5]=0x39000000 = bswap32(0x00000039)`；
  - `R11 = IMAGE_2_CPU_RX_COPY_UPDATE_FIFO_TABLE_ADDRESS=0x23c0`（按 image2 表地址）；CPU 读到 `ctx[4]=0xc0230000 = bswap32(0x000023c0)`；
  - `inst[0]=0x06008006 = bswap32(0x06800006)`（固件 word0）、`inst[1]=0x000000fc = bswap32(0xfc000000)`（word1），与 `fw_inst_binaries[2]` 完全对应。
- 【结论】pre-enable 时 CPU 读 RNR_CNTXT/RNR_INST 完全正常，且 image_2 context 确实被 driver 正确写入；由此反证 post-enable 的 pattern 不是“映射错/偏移错/驱动没写”。

### 3.3 关键文档与推断：EN=1 后 CPU 不能把 RNR_CNTXT/RNR_INST 当普通 RAM 读

- 【事实】`XRDP_RNR_REGS_AG.c:34-49` 的 `RNR_REGS_CFG_GLOBAL_CTRL_EN` 字段文档原文：
  > "Runner enable. When reset runner pipe is halted, instruction memory and context memory can be accessed by the CPU. The CPU can reset or set this bit. The firmware can reset this bit by writing to the disable bit at the runner I/O control register."
  - `EN` 是 `CFG_GLOBAL_CTRL` offset 0 的 bit0（`XRDP_AG.h:3373-3376`）。
- 【事实】`data_path_init.c:2288-2342` `rdp_block_enable()` 的顺序是：BBH RX、DISP_REOR、QM、UBUS master、TCAM，最后 `for (idx=0; idx<=RNR_LAST; idx++) ag_drv_rnr_regs_rnr_enable_set(idx,1);`（0..2）。
- 【推断（高置信）】`EN=1` 后 runner 正在运行，硬件不再把 context RAM/instruction RAM 映射给 CPU 直接读；CPU 读这些地址时得到固定的总线返回/pattern（每个 core 不同），所以 `misc sramr 1 0x18680` 永远无法读出 t13 context。p86 的“t13/t14 上下文=pattern”不能用来对比 R11/R12/R14/R16，也不能据此证明 t13 配置错误。
- 【未决】没有在 stock 上做“同一 core、同一地址、EN 从 0 到 1 前后”的完整 A/B；p113 只给了 core2 pre-enable，post-enable 是其他时刻读的 pattern。严格证明仍需在自定义 build 里在 `rdp_block_enable()` 前后各打印一次 core1 的 t13/t14 context（见 §5 P0）。但现有证据已足够排除“sramr 索引/驱动写入错误”。
- 【备选解释】post-enable pattern 也可能是 core 时钟门控/总线桥在该窗口返回的固定 idle 值；无论具体硬件机制如何，结论都是“post-enable CPU 读不能作为真实 context”。

### 3.4 正确读 context 的方法与边界

- **推荐（唯一可靠）：** 在自定义调试 build 中，于 `data_path_init.c:2517` 的 `rdp_block_enable()` **之前**，对 core1 读 `RU_BLK(RNR_CNTXT).addr[1] + MEM_ENTRY`，打印 t13/t14 的 32 word（偏移 `0x680`、`0x700`）。要按 `bswap32` 解码为寄存器值。p113 已证明该路径可读真实值。
- **也可用：** 在 `rdd_data_structures_init` 写完 `rdp_rnr_write_context` 后马上读回验证（仍是 EN=0）；或在 `rdp_block_enable` 里先只打印再 enable，注意不要插入到 QM 使能之后？RNR EN 是最后一步，QM 使能先执行；只要 RNR EN=0，CNTXT 仍可读。
- **stock 运行时：** 没有安全 shell 命令把 EN 清零（`driver/rnr set rnr_enable ...` 会停 runner，属于破坏性写；`driver/bkpt` 也会停核，且不能保证 context 可读）。不要在生产/流量场景做。`misc sramr` 只用于偏移 `<0x10000` 的 RNR_MEM 数据区。
- **`driver/rnr_cntxt get mem_entry <rnr_id> <word_index>`：** 走 `RU_REG_RAM_READ` 读 RNR_CNTXT 同一地址（`xrdp_drv_rnr_cntxt_ag.c:111-116`，`ru.h:550-553`），post-enable 预期同样得到 pattern；可以用于确认 0x18680 与 driver 读数一致，但不能据此判断 t13/t14。
- **不要把 p86/oracle 的 `0x82238000` pattern 当作 t13/t14 真实状态。** 之前基于该窗口任何“R11/R14/R16 与 stock 不同/相同”的推断都应撤回或标为无效。

## 4. stock BDMF shell 可用命令与安全边界

> 以下命令在 BDMF shell（板载 `/tmp/bdmfcli`，p114 日志显示可用；目录/命令名以 stock 6.18.69 模块为准）。`<>` 为必填，`[]` 可选。
> **严禁：`misc mr`/`misc mw` 传物理地址；`misc sramw`/`isramw`/`wakeup`/`driver/rnr set/test/ct`/`driver/rdd rtrc/sft/srt/mice/iqdmr`/`driver/cpur cras`/`driver/bkpt`/任何 `set` 命令，除非明确列为受控实验。**

### 4.1 只读、可直接用于诊断的命令

| 命令 | 作用 | 关键细节/源码 | 风险 |
|---|---|---|---|
| `misc sramr <core> <offset> <size>` | 读 RNR_MEM core 的数据区 | `misc_shell.c:905-916,1272-1274`；core 0..15，offset 相对 RNR_MEM core 基址，size 1..512。**只读 offset `<0x10000` 的数据表**；不要把它当 context 读（`>=0x18000` 只会得到 pattern） | 安全（只读、bdmf hexdump） |
| `driver/rnr get <selector> <rnr_id>` | 读 RNR_REGS 寄存器 | `xrdp_drv_rnr_regs_ag.c:2104-2132`；selector 见下；`rnr_id` 0..15，实际活跃 0..2 | 安全（只读） |
| `driver/rnr sts <rnr_id>` | 打印 `profiling_active` + `current_pc_addr`/`pc_ret` | `rdp_drv_rnr.c:693-707`；内部调 `reset_trace_fifo` + `cfg_pc_sts` 的 get（见 `xrdp_drv_rnr_regs_ag.c:1351-1357,1518-1525`） | 安全 |
| `driver/rnr grc <rnr_id>` / `gqc <quad_id>` / `gpg <quad_id>` / `cs` | 读 RNR/quad/parser 配置、DMA illegal sanity | `rdp_drv_rnr.c:710-807` | 安全 |
| `driver/rnr_cntxt get mem_entry <rnr_id> <word_index>` | 读 RNR_CNTXT 某 word（post-enable 预期 pattern） | `xrdp_drv_rnr_cntxt_ag.c:111-116`；word_index 0..511 | 安全但 **post-enable 无真实上下文** |
| `driver/rdd ptl <core> [name]` / `ptil <core> [name]` / `ptal [name]` | 列出 SRAM 表名/地址 | `rdd_shell.c:104-125`；先 `ptl 1 CPU_RX_COPY` 确认表名 | 安全 |
| `driver/rdd pte <core> <name> <0|1> <start_index> <start_addr> <number>` | 按表语义打印表项 | 例：`driver/rdd pte 1 CPU_RX_COPY_PD_FIFO_TABLE 1 0 0x14a0 4`；表名/偏移见 §5 | 安全 |
| `driver/rdd intc` | 中断合并统计 | `rdd_shell.c:120` 附近 | 安全 |
| `driver/cpur sar [ring_id]` | 列出 CPU ring（含 ring17/18 是否存在） | `rdp_cpu_ring.c:390-397` | 安全 |
| `driver/cpur vrpd <ring_id> <descriptor>` | 查看 ring 的一个 packet descriptor | `rdp_cpu_ring.c:399-403` | 安全 |
| `driver/qm get q_context <q_idx>` | 读 q268 队列上下文 | `xrdp_drv_qm_ag.c:6878-6888`；`q_idx=268` | 安全 |
| `driver/qm get rnr_group_cfg <rnr_idx>` | 读 RNR group 配置（q267/268、task14、FIFO base） | `xrdp_drv_qm_ag.c:6411-6424`；`rnr_idx=8` 对应 group8 | 安全 |
| `driver/qm get is_queue_not_empty <q_idx>` / `is_queue_pop_ready <q_idx>` / `is_queue_full <q_idx>` | 队列状态位 | `xrdp_drv_qm_ag.c:6398-6410`；`q_idx=268` | 安全 |
| `driver/qm get total_valid_cnt <q_idx>` / `dqm_valid_cnt <q_idx>` | 队列 valid 计数 | `xrdp_drv_qm_ag.c:6889+`；`q_idx=268` | 安全 |
| `driver/qm get enable_ctrl` / `debug_counters` | 全局 QM 状态/计数 | `xrdp_drv_qm_ag.c:10252+` | 安全（只读 get） |
| `driver/dqm get tokens_used` / `num_pushed` / `num_popped` | 全局 DQM 计数 | `xrdp_drv_dqm_ag.c:746-800`；无参数 | 安全 |
| `driver/dqm get head_ptr <queue_idx>` / `tail_ptr <queue_idx>` / `token_fifo <fifo_idx>` | 每队列 DQM 指针 | `xrdp_drv_dqm_ag.c` selector `:1277+` | 安全（只读 get） |
| `driver/system sanity` | 一次跑 sbpm/rnr/qm/fpm/bbh_tx sanity | `rdp_drv_system.c:38-70`（sbpm 被调两次，历史代码） | 安全 |

`driver/rnr get` 可用的 selector（`xrdp_drv_rnr_regs_ag.c:2104-2132`）：
`reset_trace_fifo`、`clear_trace_fifo_overrun`、`rnr_enable`、`rnr_freq`、`cam_stop_val`、`dma_illegal`、`cfg_cpu_wakeup`、`cfg_int_ctrl`、`cfg_int_mask`、`cfg_gen_cfg`、`cfg_ddr_cfg`、`cfg_psram_cfg`、`cfg_ramrd_range_mask_cfg`、`cfg_sch_cfg`、`cfg_bkpt_cfg`、`cfg_bkpt_imm`、`cfg_bkpt_sts`、`cfg_pc_sts`、`cfg_profiling_cfg_0`、`trace_config`、`cfg_stall_cnt1`、`cfg_stall_cnt2`、`cfg_idle_cnt1`、`cfg_jmp_cnt`、`dbg_design_dbg_ctrl`、`dbg_design_dbg_data`。

**注意：`cfg_profiling_sts` 不出现在 `driver/rnr get` 的 selector 列表里**（只在 `address` 列表里）。`driver/rnr address CFG_PROFILING_STS 1` 只返回寄存器地址，不返值；要读 `CFG_PROFILING_STS` 需自定义 debug/peek 或 chip-level 检查。`driver/rnr sts` 实际只打印 `reset_trace_fifo`（profiling status 读）和 `cfg_pc_sts`（PC/RET）。

字段解释（`XRDP_AG.h:3734-3781`）：
- `CFG_PC_STS`：`CURRENT_PC_ADDR` = bits 0..12（mask `0x00001fff`），`PC_RET` = bits 16..28（mask `0x1fff0000`）；
- `CFG_PROFILING_STS`：`TRACE_WRITE_PNT` bits 0..12（`0x00001fff`），`IDLE_NO_ACTIVE_TASK` bit13（`0x2000`），`CURR_THREAD_NUM` bits14..17（`0x3c000`），`PROFILING_ACTIVE` bit18（`0x40000`），`TRACE_FIFO_OVERRUN` bit19（`0x80000`）。
- `GLOBAL_CTRL.EN` = bit0（offset 0）。

### 4.2 会改变状态/高风险命令（非必要不要使用）

| 命令 | 副作用 | 说明 |
|---|---|---|
| `misc mr <addr> ...` / `misc mw ...` | 裸 kernel VA 读写 | **物理地址必崩**（22:25 已实证）；只允许传已知安全 kernel VA，但 BDMF 诊断不应使用 |
| `misc sramw <core> <addr> <data>` / `isramw ...` | 写 RNR SRAM | 可破坏固件/表；禁止 |
| `misc wakeup <core> <task>` | 写 RNR `CFG_CPU_WAKEUP`，向 runner scheduler 发唤醒请求 | 源码 `misc_shell.c:922-930`；仅在受控空闲实验、且明确知道目标 task 时使用；不要在流量中随意调用 t13/t14（可能造成 PD 双重处理/状态破坏） |
| `driver/rnr set ...` / `driver/rnr test ...` | 改 RNR 配置/强制测试 | 禁止；包括 `set rnr_enable 1 0`（停核）、`set cfg_cpu_wakeup`、`set trace_config` |
| `driver/rnr ct <rnr_id> <disable_wakeup_log> <trace_mode> <task_id>` | 配置 tracer（写 trace_config） | 不是只读；p112 因 probe/stock 符号冲突未能同载，暂不列为安全命令；如确有维护窗口再按恢复参数使用 |
| `driver/rnr_cntxt set mem_entry ...` | 写 RNR context | 禁止（会破坏上下文） |
| `driver/rdd rtrc / sft / srt / mice / iqdmr` | 改 trace/ring 阈值/缓存 | 禁止；`rdd_shell.c:117-131` |
| `driver/cpur cras <ring> <admin>` | 改 ring admin 状态 | 禁止；`rdp_cpu_ring.c:405-408` |
| `driver/ru log/mode/parse` | 改 RU 访问日志/解析状态 | 避免；`driver/ru check` 可能只读，但未逐个核，默认不用 |
| `driver/bkpt ...` | 设断点/暂停 RNR 核 | 高危；`rdp_drv_bkpt_cli_init`；仅芯片级调试且可恢复时用 |
| 所有 `driver/* set`、`test` | 修改硬件 | 除本文明确列出的只读 `get` 外一律不执行 |

## 5. 最小上板实验（按优先级）

### P0-1（不改状态，先做）：stock vs probe 的 RNR 数据表/QM/DQM 对齐快照

在 stock（k618p65/p112/p114 任一可达 shell 的构建）和 M3 probe（stage3/p86/p104）上执行同一组只读命令，间隔 1–2 秒做两次（idle → 小流量 ARP），记录前后差值：

```
# RNR image_1 数据表（core1 base=0x82220000，以下 offset 均 <0x10000）
misc sramr 1 0x13f0 16     # CPU_RX_COPY_DISPATCHER_CREDIT_TABLE 3 words + TASK_IDX
misc sramr 1 0x1480 64     # CPU_RX_COPY_PD_FIFO_TABLE 4 entries x 16B (q267/q268)
misc sramr 1 0x16c0 32     # CPU_RX_COPY_UPDATE_FIFO_TABLE 8 entries x 4B
misc sramr 1 0x15e0 16     # CPU_FEED_RING_DESCRIPTOR_TABLE
misc sramr 1 0x400 32      # CPU_RX_SCRATCHPAD 抽样（512B 表）
misc sramr 1 0x13d0 16     # CPU_RX_PSRAM_GET_NEXT_SCRATCHPAD
misc sramr 1 0x13c8 8      # CPU_RX_INTERRUPT_ID_DDR_ADDR
misc sramr 1 0x13ec 8      # CPU_RX_INTERRUPT_SCRATCH
misc sramr 1 0x1678 8      # CPU_RX_COPY_LOCAL_SCRATCH
misc sramr 1 0x1670 8      # CPU_RECYCLE_RING_INTERRUPT_COUNTER_TABLE

# 表语义（先确认表名）
driver/rdd ptl 1 CPU_RX_COPY
driver/rdd pte 1 CPU_RX_COPY_PD_FIFO_TABLE 1 0 0x14a0 4
driver/rdd pte 1 CPU_RX_COPY_UPDATE_FIFO_TABLE 1 0 0x16c0 8
driver/rdd intc

# QM/DQM（q268；DQM 全局 + per-queue）
driver/qm get q_context 268
driver/qm get rnr_group_cfg 8
driver/qm get is_queue_not_empty 268
driver/qm get is_queue_pop_ready 268
driver/qm get is_queue_full 268
driver/qm get total_valid_cnt 268
driver/qm get dqm_valid_cnt 268
driver/qm get enable_ctrl
driver/dqm get tokens_used
driver/dqm get num_pushed
driver/dqm get num_popped
driver/dqm get head_ptr 268
driver/dqm get tail_ptr 268

# RNR 运行状态（只读）
driver/rnr get rnr_enable 1
driver/rnr get cfg_pc_sts 1
driver/rnr get cfg_cpu_wakeup 1
driver/rnr get cfg_ddr_cfg 1
driver/rnr get cfg_psram_cfg 1
driver/rnr get cfg_gen_cfg 1
driver/rnr sts 1
driver/rnr cs

# CPU ring（看 ring17/18 是否存在；stock 预期有，probe 无）
driver/cpur sar
driver/system sanity
```

**判读要点：**
- 【事实】`0x13f0` 起 3 words：stock 动态 `0x13f4==VIQ28 CREDIT_CNT`、`0x13f8==(credit-16) mod 4096` 的 byte-swap 形式（`stock-copycredit-traffic.txt`；p86/probe 冻结在 credit=20：`0x13f4` raw `14000000`、`0x13f8` raw `00000400`）；`0x13f0` 恒 0。
- 【事实】`0x1480` 表 4×16B：q267 占 0x1480/0x1490，q268 占 0x14a0/0x14b0；`PDFIFO_PTR` raw 解码 `WR=(raw>>0)&0xf`、`RD=(raw>>8)&0xf`（q268 的 `0x901` 表示 WR=1、RD=9，差 8 words=2×16B entries，2 个 pending；stock idle `0x808` 表示 WR=RD=0）。`PD VALID` 在 4B word0 的 byte0 bit7（大端）或 `VALID_READ_G=MREAD_8(byte0)&0x80`。
- 【事实】`0x16c0` 是 `RDD_UPDATE_FIFO_ENTRY_DTS[8]`，每项 4B 大端：valid bit0，`pd_fifo_write_ptr` bits2..15，`queue_number` bits23..31；q268 的 update entry 索引=8，raw 指针在 `UPDATE_FIFO_PTR[8]`（WR bits0..8，RD bits9..15）；probe 的 `0x16c0` 全 0 且 UPDATE_FIFO 5/5，stock idle 也全 0。
- 【事实】`0x15e0` feed ring：probe p104/p86 为 `10000041 ff3f0000 0000b00b 00000200`（ridx=2, widx=16383, base=0x0bb00000, entries=16384）；stock p112 `10000041 7f010000 0000fc0b 00008c01` 动态（widx/ridx 随流量变）。
- 【事实】`0x13d0` 是 4×4B PSRAM_GET_NEXT_SCRATCHPAD；p86/p111 初值 0，stock 是否动态需本次实测。`0x400` scratchpad 512B（64×8B）两边初值 0。
- 【推断】如果 probe 的 `0x13f4/0x13f8` 在整个流量期间保持 20（无变化），而 stock 动态，则 dispatcher 的 credit 回写确实没有到达 RNR；但不要用 post-enable context 证明 t13 是否读它。
- 注意：`driver/qm get` 参数名在源码里是 `q_idx`，用数字 268 即可；`rnr_group_cfg` 参数是 `rnr_idx`，q268 属于 group8，用 8。

### P0-2（需自定义 build）：在 `rdp_block_enable()` 之前打印 core1 的 t13/t14 真实 context

- 目的：确认 image_1 t13/t14 的 R11/R12/R14/R16 是否与 `rdd_init.c:570-579` 期望一致；并确认 post-enable pattern 与 pre-enable 真值无关。
- 做法（最小 patch，仅加打印、不改初始化）：
  - 在 `port/rdpa-core/rdp_subsystem/data_path_init.c:2511-2517` 已存在的 `pre-enable core2 ctx` 打印旁边，加一段读 `RU_BLK(RNR_CNTXT).addr[1] + RU_REG_OFFSET(RNR_CNTXT,MEM_ENTRY)` 的 `ctx1[0..16]`；再单独打印 t13 起点 `ctx1+0x680`、t14 起点 `ctx1+0x700` 的 word 0..16（16 words 足够覆盖 R0..R16）。
  - 期望（参考 `rdd_init.c:570-579`，全部 bswap32 后）：
    - t13 (thread 13, 偏移 0x680): R16=`0xD940000`，R14=`0x13d00400`，R12=`0`，R11=`0x13f01480`（即 R11 low=0x1480、high=0x13f0）；
    - t14 (thread 14, 偏移 0x700): R16=`0xD5C0000`，R12=`0xD9`，R11=`0x16c0`。
  - 如果打印值等于上述 bswap，说明 host 写入/上下文初始化正常；若不等，再查 `rdd_data_structures_init` 是否跑 image1 分支、core 映射或代码覆盖。
  - 注意：p113 的 `bgw-rnr` 构建在 `system_post_init_ex` 崩过；先使用已验证到 shell 的 p114 构建基线，再只增加 pre-enable core1 打印，避免同时引入其他调试改动。

### P1（只读）：观察 post-enable 的 RNR 运行状态与 t13/t14 是否被调度

- `driver/rnr get cfg_pc_sts 1`（多采几次）只能看到当前 PC/返回地址，不能可靠统计 t13/t14 占比；`driver/rnr sts 1` 可看 `profiling_active` 与当前 PC，`driver/rnr get clear_trace_fifo_overrun 1` 可只读查看 trace FIFO 是否 overrun。
- 【事实】p112 stock pcsample 显示 `threads[13]=threads[14]=0`、t3≈97% active；p104 M3 trace 同样 t13/t14 total_cnt=0，只有 t3 活跃；pcsample 的 PC-window 计数不能当作 t13/t14 真实执行证据。
- 若必须拿到调度 trace：在自定义 build 中加入只读/低侵入的 RNR trace 记录或读取 `CFG_PROFILING_STS`/trace buffer（`driver/rnr ct` 会写 `trace_config`，不是只读；stock 与 probe 模块不能同载，p112 已遇到 `drv_fpm_alloc_buffer` duplicate symbol）。
- 【推断】结合 M3 的 q268 PDFIFO 在 host ARP 前即 `0x901`（2 个 pending）、UPDATE_FIFO 5/5 空、copy_pd valid 冻结，最可能的是 t13/t14 在 init 完成后卡在内部 wait 或从未被正确唤醒；这需要在自定义 build 的 pre-enable 真值 + 后续运行 trace 中确认。

### P1（受控）：用 `misc wakeup` 验证 QM group8 唤醒条件（可选，低优先级）

- 【事实】`misc wakeup <core> <task>` 直接调用 `ag_drv_rnr_regs_cfg_cpu_wakeup_set(core, task)`；`CFG_CPU_WAKEUP` 文档（`XRDP_RNR_REGS_AG.c:2205-2234`）："Writing to this register generates a request towards the runner scheduler." 这是 host 强制唤醒，不等于正常 QM/VIQ28 的硬件唤醒路径。
- 【事实】p92 在 M3 上写 core1 CFG_CPU_WAKEUP=13/14，q268 popped/PD/VIQ28 均不变；p87 poke 0x13f0 也无效。
- 若在 stock 空闲时做受控实验：先在无流量时执行 `misc wakeup 1 14` 或 `misc wakeup 1 13`，再读 `cfg_pc_sts`/q268 表；只能在可重启、无业务流量的实验窗口做；**不作为根因修复手段**。

### P2（可选）：用 `bgw_txd` 的 post-enable ctx 打印验证“pattern 与真实 context 无关”

- 【事实】`port/rdpa-core/rdpa/rdpa_cpu_ex.c:915-929` 定义 `bgw_txd`/`bgw_txs`/`bgw_txd_rate` module params；`bgw_txd_summary`（:1292-1400）每 8 个 tick 用 `pr_debug` 打印 core2 的 `PD/UPDATE FIFO`、`ctx[0..7]` 和 `cx[32..41]`（thread0/thread1）以及各 `rnr_enable/cfg_pc_sts`。
- 【事实】当前 build_dir 模块（sha 375bbed7...）不含 `bgw-txd` 字符串；这是 `port/rdpa-core` 源码树里的独立调试补丁，需重建模块或在自定义 build 中打开。
- 【推断】该 summary 在 post-enable 打印的 `ctx` 预期是重复 pattern（因为与 p113 pre-enable 读同一地址机制不同）；若如此，可直接在 stock 正常流量下证明“post-enable ctx 读 pattern 与 t13 是否工作无关”。但启用 `bgw_txd` 只改调试打印，不改数据面；需重建构建。

### P2（只读）：CPU ring / feed / recycle 闭环对比

- `driver/cpur sar` 检查 ring17/18 是否存在（stock 有，probe `recycle_rings=0` 时没有）；`driver/cpur vrpd <ring> <desc>` 查看 ring descriptor；`driver/rdd intc` 看中断合并计数。
- 【事实】`port/rdpa-core/rdp_subsystem/rdp_cpu_ring.c:390-406` 注册 `sar`/`vrpd`/`cras`；stock 6.18 全量栈默认有 ring17/18 + feed/recycle kthread + `cpu_post_init_ex`/`system_post_init_ex`；probe 默认 `recycle_rings=0` 时缺这些闭环（`stock-host-extra*.md`），这是另一个需要对比的方向，但与“post-enable context 读不到”是两个独立问题。

## 6. 对既有结论的修正与未决清单

### 6.1 修正

1. **`misc sramr 1 0x18680` 读到 pattern ≠ t13 context 异常**：该窗口在 RNR enable 后不对 CPU 暴露真实 context；p86/oracle 中把 pattern 当作 t13/t14 上下文并做 R11/R12/R14/R16 对比的结论无效。
2. **p113 `addr=ffff800084250000` 不是 RNR index 12/0x82500000**：按 p100 的 `VA-phys=0xffff800002000000` 换算为 phys `0x82250000 = RNR_INST[2]`。
3. **`misc mr` 不可用于读 RNR 物理地址**：`misc mr` 无 ioremap/范围检查，物理地址裸解引用会 synchronous external abort（22:25 已发生）；正确入口是 `misc sramr` / `driver/rdd pte` 或 `driver/rnr get`。
4. **RNR_LAST=2**：`rdp_block_enable()` 只使能 core0..2；不要把 `RNR_*_ADDRS[16]` 的 16 个索引都当成活跃 runner。

### 6.2 未决

1. core1 t13/t14 的 pre-enable 真实 context 尚未采集（p113 只有 core2 pre-enable）；需 P0-2 自定义 build 确认。
2. post-enable context 读回 pattern 的具体硬件机制（context RAM 访问限制 vs 总线 idle 返回值）无芯片手册直接说明，但“不能作为真实上下文”已可确认。
3. `driver/rnr get cfg_profiling_sts 1` 不可用（selector 不在 get 列表）；若需要该寄存器值，需要自定义 build/peek 或已有的 chip-level 路径。
4. p113 在 `system_post_init_ex` 的崩溃根因未定位；上板优先用 p114；若需使用带 `bgw-rnr` 的构建，先确认串口能到 shell 且无 Oops。
5. stock 与 probe 的 `0x13f4/0x13f8` 动态性、ring17/18、feed/recycle kthread 的差异仍需上板 P0/P2 实测；不要把 `0x13f0` 等表的差异直接归因于 t13 context。

## 7. 最小上板命令（一页执行卡）

```
# 仅只读。建议先 idle 一次、发起 10 个 ARP 后再一次，比较 q268/credit/DQM。
misc sramr 1 0x13f0 16
misc sramr 1 0x1480 64
misc sramr 1 0x16c0 32
misc sramr 1 0x15e0 16
misc sramr 1 0x400 32
misc sramr 1 0x13d0 16
driver/rdd ptl 1 CPU_RX_COPY
driver/rdd pte 1 CPU_RX_COPY_PD_FIFO_TABLE 1 0 0x14a0 4
driver/rdd pte 1 CPU_RX_COPY_UPDATE_FIFO_TABLE 1 0 0x16c0 8
driver/qm get q_context 268
driver/qm get rnr_group_cfg 8
driver/qm get is_queue_not_empty 268
driver/qm get is_queue_pop_ready 268
driver/qm get is_queue_full 268
driver/qm get total_valid_cnt 268
driver/qm get dqm_valid_cnt 268
driver/dqm get tokens_used
driver/dqm get num_pushed
driver/dqm get num_popped
driver/rnr get rnr_enable 1
driver/rnr get cfg_pc_sts 1
driver/rnr sts 1
driver/cpur sar
driver/system sanity
```

禁止：`misc mr`/`mw` 传物理地址、`misc sramw`/`isramw`、`misc wakeup`（非受控窗口）、`driver/rnr set/test/ct`、`driver/rdd rtrc/sft/srt/mice`、`driver/cpur cras`、`driver/bkpt`。
