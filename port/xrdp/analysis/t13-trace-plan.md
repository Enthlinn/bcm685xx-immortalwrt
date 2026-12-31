# task-77：stage3 流量窗口捕获 t13 —— RNR core1 profiling trace 与寄存器采样方案

日期：2026-12-25；范围：只读源码/既有日志；只允许写本报告。
当前源码核验基准：`port/xrdp/xrdp_m3_probe_main.c`（2026-12-25 05:40 版本；行号会随 p120/其他并发修改漂移，合并时以函数名和紧邻代码块为锚点）。

## 0. 结论（先看）

- **不需要**新写 trace 驱动或直接改 gen-src。现有 `xrdp_m3_rnr_trace_run()` 已能在 stage3 结束后的流量窗口运行；首选把它接到一个一次性 sysfs 触发参数（仿现有 `diag_dump`），**不要**把 1–3 秒的 `msleep()` 直接插入 `run_stage3()` 中段，否则会阻塞 `run_m3_rx()`/lport bring-up，而且 host 流量根本还没建立。
- 触发时机：`insmod stage=3 ... rnr_trace_ms=2000 rnr_trace_mode=1 rnr_trace_task=13 rnr_trace_wakeup_log=1 rnr_trace_wrap=1`；等模块加载完成、lport up、host 侧先看到/制造 q268 流量后，shell 执行 `echo 1 > /sys/module/xrdp_m3_probe/parameters/rnr_trace_run`，同时另一 shell 或 `diag_ms` 抓 live dump。
- 若要在 stage3 的可控窗口内自动启动，可做两阶段增强：在 data_path_init 成功时**只 arm（写 trace cfg、清 FIFO）**，等 lport bring-up/模块加载完成后由一个延迟 work 或 sysfs `start` 触发停止并 dump。但那需要额外的 work 生命周期/异常收尾代码，**首轮不建议**；先证明 t13 在 post-stage3 窗口是否有事件。
- 关键判据：先看 trace 前后 q268 的 DQM pushed/total_valid 是否真的增长。**没有流量增长时，all-FF 不能说明 t13 没醒**。有流量时再看是否出现 `task=13` 的 ev1/ev2（执行）或 ev3（wakeup log）；同时用 live dump 读 `PROFILING_STS.CURR_THREAD_NUM` / `CFG_PC_STS`。
- 注意当前 probe 日志的 `acc=` 不是独立累加器：`RDD_TRACE_EVENT_ACC_TYPE_READ` 与 `TASK_PC` 重叠读取同一 13 位字段（`port/rdpa-core/rdd/rdd_data_structures_auto.h:1231-1234` 与 `:1175-1178`）。日志里 `pc=raw<<2`、`acc=raw`；判读 t13 时不要被两个字段名误导。

## 1. 现有 trace 实现的复用可行性（逐调用）

### 1.1 已存在的实现（当前行号）

- 参数：`port/xrdp/xrdp_m3_probe_main.c:285-300`。
  - `rnr_trace_ms` 0=off；`rnr_trace_mode` 0=all tasks / 1=single task；`rnr_trace_task` 默认 13；`rnr_trace_wakeup_log` 0=disabled / 1=enabled；`rnr_trace_wrap` 默认 1。全部是 `0444` 开机参数。
  - init 时 clamp：`rnr_trace_ms` 100..3000ms、`rnr_trace_task` <=15、`rnr_trace_mode` 归 0/1、`rnr_trace_wakeup_log` 归 0/1，见 `:6301-6320`。
- 三个 helper：
  - `xrdp_m3_rnr_trace_baseline()`：`:5354-5434`（baseline 只读状态；先检查 `ctx.remapped`）。
  - `xrdp_m3_rnr_trace_dump()`：`:5436-5499`（读 core1 trace buffer，跳过 0，遇 `0xffffffff` stop，打印 `ts/ev/task/pc/acc`）。
  - `xrdp_m3_rnr_trace_run()`：`:5501-5608`。
- `run()` 的完整次序（与当前源码一致）：
  1. `if (!rnr_trace_ms) return 0;` 并打印 `(stage4; ...)` 旧标签（`:5511-5515`）。
  2. `xrdp_m3_rnr_trace_baseline("pre")`（`:5516`）——捕获 traffic 前 q268 ring/PDFIFO/UPDATE/VIQ28/DQM。
  3. `drv_rnr_profiling_core_init(1)`（`:5518`）——配置 core1 trace_config/profiling_cfg_0，memset trace buffer 成 0xff，不碰调度表。
  4. `reset_trace_fifo`/`clear_trace_fifo_overrun` 先写 1、再写 0 的脉冲（`:5521-5526`），随后 trace_config get/改/ pulse set 1→set 0/get 回读（`:5528-5558`）。
  5. `cfg.enable_quads[0]=1; cfg.num_cycles=rnr_trace_ms*1000000; xrdp_rnr_profiling_set_config(&cfg)`（`:5560-5563`），`msleep(rnr_trace_ms)`（`:5570-5571`）。
  6. `xrdp_rnr_profiling_get_result()` + UBUS profiling_status_get（`:5577-5585`）。
  7. `ag_drv_ubus_slv_profiling_cfg_set(0,0,0,0)` 停 profiling；读 quad0 profiling config 后把 `enable_trace_core_0..3` 全清 0 再写回，`mdelay(2)`（`:5587-5603`）。
  8. `xrdp_m3_rnr_trace_dump()`，再 `xrdp_m3_rnr_trace_baseline("post")`（`:5605-5606`）。
- 当前调用点：只在 stage4 init 中 `if (rnr_trace_ms) xrdp_m3_rnr_trace_run()`（`:6483-6491`，`drv_rnr_cores_addr_init()` 之后）；stage3 不调用；`rnr_trace_ms && stage != 4` 时只打印 warn（`:6428-6430`）。

### 1.2 为什么 stage3 结束以后可以直接复用

- stage3 的 `data_path_init(&ctx.dpi)` 会调用 `drv_rnr_cores_addr_init()`、`drv_rnr_mem_init()`、`drv_qm_update_queue_tables()`、`drv_rnr_load_microcode()`，见 `port/rdpa-core/rdp_subsystem/data_path_init.c:1181-1184`；结束后 `rdp_runner_core_addr[1]`、RNR_MEM/RNR_REGS 的映射和 trace buffer 地址都已经有效。
- baseline/dump 只依赖 `ctx.remapped`（例如 `:5368-5371`、`:5442-5450`）和 `rdp_runner_core_addr[1]`。stage3 成功后这些都已满足。
- trace run 只在进程上下文 sleep；没有新增 timer/kthread/work 需要注销。与现有 `diag_dump` 的 sysfs 一次性写入口最匹配（原型见 `:5955-5982`）。
- 正在运行的 `diag_ms` live timer/`recycle_rings` kthread 不持有 `xrdp_m3_rnr_trace_run` 所需锁；live dump 的 `xrdp_m3_live_lock` 与 trace 无关，可以在 trace 的 `msleep()` 期间由另一个 shell 写 `diag_dump` 抓中间态（但两者都读 RNR/QM，注意日志顺序，不改变硬件数据路径）。

### 1.3 复用前提和扰动/风险（必须知道）

1. **probe 只在 profiling，但会碰 4 个 core 的 trace 单元。** `xrdp_rnr_profiling_set_config(&cfg)`（`port/rdpa-core/rdp_subsystem/rdp_drv_rnr.c:838-883`）遍历所有 quad/lane；BCM6858 下 `enable_quads[0]=1` 会使 quad0 的 `enable_trace_core_0..3` 都置 1（源码见同一函数按 quad 设置每个 core 的 trace enable）。`drv_rnr_profiling_core_init(1)` 仅把 core1 trace_config 设成 single task/指定 task；core0/2/3 仍沿用它们各自的 trace_config。结束时当前 `run()` 会把 quad0 的 4 个 trace enable 全清 0（`:5587-5603`），不会残留开启。
2. **会清 trace FIFO 和 trace buffer。** `reset_trace_fifo`/`clear_trace_fifo_overrun` 和 `drv_rnr_profiling_core_init(1)` 的 memset 只针对 profiling trace，不是 QM 的 PDFIFO/UPDATE FIFO，也不是 RNR 调度/credit 表；但若系统上另有 profiling 使用者，先不要并发跑。t13 trace 排空/停止前不要同时跑第二份 trace。
3. **stage3 中段不能放阻塞 trace。** 如果放在 `run_m3_rx()`（`:6212`）或 lport bring-up（`:6241`）之前，`msleep(2000)` 会阻塞 RX/lport 初始化，host 也没有链路，窗口内不会有真实流量；放在 stage3 末尾（`:6263` 后）虽然主机可能已 up，但 `insmod` 返回前仍会阻塞且链路是否就绪不确定。因此默认选择“加载完成后由 sysfs 触发”。
4. **trace 不是流量源，也不保证流量存在。** trace 开启后若没有 host 包到达，q268 DQM pushed 不变，trace all-FF 是正常空窗口，不是根因证据。
5. **PC 字段单位必须双写。** dump 打印 `pc=(u16 pc)<<2`；`acc` 实际是同一个 `TASK_PC` 的 raw 13 位值（`rdd_data_structures_auto.h:1231-1234` 读取 offset2 bits0..11，`TASK_PC` 同位置）。因此日志中的 `pc=0x1888, acc=0x622` 是 raw=0x622、字节地址=0x1888。`CFG_PC_STS` 的 `CURRENT_PC_ADDR` 字段（`XRDP_AG.h:15765-15771` 附近）也按 vendor shell 原样打印（p118 rnr1 的 `pc=0x4fa`、p119 的 `0x44b...`）；协议单位是 word 还是 byte 在本文不做硬结论，报告时同时列 raw 和 `raw<<2`，用已知事件（t3 的 `0x1888`）交叉校准。
6. **`rnr_trace_ms` 的 2 秒阻塞只发生在 trigger 调用者。** 用 `echo 1 > rnr_trace_run` 时阻塞的是那个 shell，host 侧发包脚本应在另一台机/后台提前运行；trace 开始时 `baseline pre`，结束 `baseline post`，两者之间正好覆盖本次 host 流量。
7. **no wrap / wrap 的取舍。** `wrap=1` 会循环覆盖，适合 t13 事件稀疏、要保留窗口末尾的情况；若事件很多而 t13 只在开头短暂出现，`wrap=1` 会把它覆盖掉，此时应在同一流量窗口做一次 `wrap=0` 对照（或缩短到 1000ms 重跑）。不要只看一次结果。
8. **`rnr_trace_ms=0` 会直接 return 0。** 若加载 stage3 时没有带 `rnr_trace_ms>0`，sysfs 写 1 前必须 rmmod/reinsmod（这些参数是 0444）。可选增强是把 `rnr_trace_task/mode/wakeup_log` 改成 0644 便于同一模块内切换，但当前最小改动不需要改它们。
9. **stage 限制。** 只有 stage3（data_path_init 已成功）和 stage4（已 `drv_rnr_cores_addr_init()`）可以触发；stage0/1/2/5 没有完整的 RNR/QM 映射和 stage3 上下文，应返回 `-ENODEV`/`-EINVAL`。

### 1.4 trace log 的已知语义以及 t13 特别注意

- `trace_mode=0`：现有 p100-A / p104 日志显示记录 ev1/ev2 的调度进入/退出事件，经过的 task 会以 `task=` 出现（如 p100-A 全为 task3、p104 有 task3 及偶发 task1/7）。`trace_mode=1` + `task=N` 只保留目标 task 的 trace；`wakeup_log=1` 时 p100-B 的 N=3 还出现 `ev=3, task=0, pc=0x4` 的唤醒日志事件，与 `ev=1 task=3 pc=0x1888` 交替出现。
- 证据行：`port/owrt-test/logs/p100-trace-A-raw.txt:95,114`（mode=0+task3+wakeup_log1）；`port/owrt-test/logs/p100-trace-B-raw.txt:95,114`（mode=1+task3+wakeup_log1：ev3 + ev1）；`port/owrt-test/logs/p104-trace-all.txt:96,113`（mode=0+wakeup_log0：ev1/ev2）；`port/owrt-test/logs/p100-trace-D-raw.txt:95,114`（mode=1+task13 当时是 all-FF，注意那是在 stage4 空闲窗口，没有流量）。
- 对 t13 的推荐配置：**先** `mode=1, task=13, wakeup_log=1`（识别 t13 的 ev1/ev2 执行 + ev3 wakeup 日志）；**再** `mode=0, wakeup_log=0`（看实际活跃任务集合和是否出现 t13）；两者都要与“同一窗口 q268 DQM pushed 增长”配对。若只有一次 insmod 预算，先跑 `mode=1 task=13 wakeup_log=1`，后续 reload 再换 t14/ mode0 对照。

## 2. 首选方案：一次性 sysfs 触发（最小 patch 草案）

只改 `port/xrdp/xrdp_m3_probe_main.c`（不改 gen-src、不改硬件配置、不改 probe 数据路径）。下划线行号为 05:40 版本的当前行号，合并时按函数名匹配。

### 2.1 patch 清单

| 位置（当前行号） | 改动 | 理由/风险 |
|---|---|---|
| `:285-300`（可延后） | `MODULE_PARM_DESC` 的 “Stage4 ...” 改为 “Stage4 auto or Stage3 via rnr_trace_run”；`:285` 注释同步 | 仅文档，避免误以为 stage3 不可用 |
| `:5608` 之后（`xrdp_m3_rnr_trace_run()` 结束、`xrdp_m3_various_name()` 之前） | 新增 `xrdp_m3_rnr_trace_run_set/get/ops` 与 `module_param_cb(rnr_trace_run,...0644)`；新增 `atomic_t` busy 保护 | 复用现有 run/dump；不新开线程/work。**busy 保护**防止两次 echo 并发 |
| `:6428-6430` | stage!=3 && stage!=4 才 warn；stage3 不再警告 | 否则 stage3 加载时会误报“不会运行 RNR trace” |
| `:5513-5515`（可选） | 把打印里的 `(stage4; ...)` 改为带 `stage=%d` 的通用文字 | 避免实验日志误导 |
| `:6486-6487`（可选） | 若 stage4 自动调用也用同一 busy：在调用前后 `atomic_cmpxchg`/set | 防止模块参数在 init 期间被用户并发写导致 double trace |
| `:133` 或 `:285` 附近 | 如加入 busy 变量：`static atomic_t xrdp_m3_rnr_trace_busy = ATOMIC_INIT(0);` | 需 `<linux/atomic.h>`（当前文件已包含，见 p118 版本头） |
| 不修改 | `run_stage3()` 不插入 trace；不改 `drv_rnr_profiling_core_init` / `xrdp_rnr_profiling_set_config`；不改 QM/DQM/credit 表 | 保护数据路径；等 wired p120 合并后再按 lead 决定 |

### 2.2 关键片段（伪代码可直接落地）

在 `:5608` 后（或 `xrdp_m3_various_name` 之前）加入：

```c
static atomic_t xrdp_m3_rnr_trace_busy = ATOMIC_INIT(0); /* 建议放参数区但此处也行 */

static int xrdp_m3_rnr_trace_run_set(const char *val, const struct kernel_param *kp)
{
	int v = 0, rc;

	(void)kp;
	rc = kstrtoint(val, 0, &v);
	if (rc)
		return rc;
	if (!v)
		return 0;
	if (!rnr_trace_ms)
		return -EINVAL;             /* loaded stage3 without rnr_trace_ms>0 */
	if (!ctx.remapped || !rdp_runner_core_addr[1])
		return -ENODEV;            /* stage3 data_path_init/stage4 init not done */
	if (atomic_cmpxchg(&xrdp_m3_rnr_trace_busy, 0, 1))
		return -EBUSY;             /* a second echo while trace is active */
	rc = xrdp_m3_rnr_trace_run();   /* blocks for rnr_trace_ms */
	atomic_set(&xrdp_m3_rnr_trace_busy, 0);
	return rc;
}

static int xrdp_m3_rnr_trace_run_get(char *buf, const struct kernel_param *kp)
{
	(void)kp;
	return scnprintf(buf, PAGE_SIZE, "%d\n",
			 atomic_read(&xrdp_m3_rnr_trace_busy));
}

static const struct kernel_param_ops xrdp_m3_rnr_trace_run_ops = {
	.set = xrdp_m3_rnr_trace_run_set,
	.get = xrdp_m3_rnr_trace_run_get,
};
static int rnr_trace_run;
module_param_cb(rnr_trace_run, &xrdp_m3_rnr_trace_run_ops, &rnr_trace_run, 0644);
MODULE_PARM_DESC(rnr_trace_run, "Write 1 to run RNR core1 profiling trace now after stage3 is loaded (or stage4); duration/parameters from rnr_trace_* params");
```

说明：`atomic_cmpxchg` 的返回 0 表示抢占成功；失败返回旧值（1）→ `-EBUSY`。`get` 返回 busy 而不是固定 0；若想严格仿 `diag_dump` 可返回 0，但 busy 更利于排查。

### 2.3 其他两处小改动

```c
/* :6428-6430 当前 */
if (rnr_trace_ms && stage != 3 && stage != 4)
	pr_warn("xrdp_m3: rnr_trace_ms=%u only applies to stage=4 (auto) or stage=3 (trigger via rnr_trace_run); stage=%d will not run\n",
		rnr_trace_ms, stage);
```

```c
/* :5513 可选：去掉硬编码 stage4 */
pr_info("xrdp_m3: rnrtrace start ms=%u mode=%u task=%u wakeup_log=%u wrap=%u (stage=%d; RNR core1 profiling trace)\n",
	rnr_trace_ms, rnr_trace_mode, rnr_trace_task,
	rnr_trace_wakeup_log, rnr_trace_wrap, stage);
```

若把 busy 也用于 stage4 自动 trace：`static atomic_t ...` 放在 `:285` 附近，并把 `:6486-6491` 改为先 `atomic_set(...,1)` 再调用、返回后清 0；这样即使 module params 在 init 期间可见，用户并发 echo 也会得到 `-EBUSY`。

### 2.4 备选：仅当首轮证实在 post-stage3 窗口无 t13 事件，才考虑启动窗口提前

**不要**默认在 `run_stage3()` 里插 `xrdp_m3_rnr_trace_run()`：即使放在 `:6263` 后，它会在 `diag_all` 与 live timer 装配前阻塞，且无法保证 host 侧已经在 2 秒内完成发包，还会让一次 insmod 变慢 1–3 秒。若必须覆盖“lport bring-up 之前就已经 t13 卡住”的场景，建议做**分离的 arm/stop**（新接口，非首轮）：

- 在 `run_stage3()` 的 `data_path_init` 成功、且 `direction` 初始 token credit 完成后（约 `:6197` 后），只调用 `drv_rnr_profiling_core_init(1)` + trace_config 配置 + `enable_quads[0]=1`，但不 sleep。
- 在 `:6241` lport bring-up 之后、`diag_all` 之前（或由一个 delayed work 在加载完成后 1s）调用 stop + dump；最坏情况需处理 insmod 失败/提前返回时停 trace 的清尾。
- 这会拖住 lport bring-up 且让 profiling 激活期间进入 `run_m3_rx()` 的 IRQ/线程，扰动比 post-stage3 大得多。只有在 post-stage3 的 trace 证实 q268 有流量而 t13 **完全没有** events 时，才值得实现。当前先做方案 A。

### 2.5 推荐操作步骤（一次完整实验）

1. host 侧（或另一台 PC）准备循环 ARP/ping 到板卡 LAN1（先确认 p118 所显示 lport port1 up、board 侧收包）；不要用 `tx_test` 代替 host 流量，因为 `tx_test` 只证明 q161 TX 门铃。
2. 板侧加载：`insmod xrdp_m3_probe.ko stage=3 enable_writes=1 ... lport_ports=0xf tx_port=1 ... rnr_trace_ms=2000 rnr_trace_mode=1 rnr_trace_task=13 rnr_trace_wakeup_log=1 rnr_trace_wrap=1 diag_ms=2000`（其他参数沿用 p120 的 wired 配置）。
3. 等 insmod 返回，确认 host 循环已启动，先在 dmesg 看 `q268` 的 DQM pushed 是否在涨；随后两个 shell：
   - shell A：`echo 1 > /sys/module/xrdp_m3_probe/parameters/rnr_trace_run`（阻塞约 2s，内部打印 pre/trace/stop/dump/post）。
   - shell B：在 A 阻塞期间每 ~200–300ms `echo 1 > .../diag_dump` 抓 3–5 个 live 点；若 `diag_ms=2000` 已开启，也可直接等它的 live[timer]。
4. 收 dmesg 后先比较 `rnrtrace baseline[pre]` 与 `baseline[post]` 的 q268 DQM/qm；再比较 `baseline` 与 `dump`。
5. 第二次加载做对照：`rnr_trace_task=14`（T14 对照，验证 trace 配置本身正常）；第三次可 `mode=0 wakeup_log=0` 看全局 active tasks。
6. 每次实验只改变一个参数；若 2s 窗口内 trace 被 128 项覆盖（打印到末尾无 0xffffffff 且 ev 数很多），改 `wrap=0` 或 `rnr_trace_ms=1000` 重跑。

## 3. 还应补采的 peek/寄存器地址与判读

### 3.1 地址清单（物理地址；core1=image1 的运行核）

| 对象 | 地址 | 说明/来源 |
|---|---|---|
| RNR core1 寄存器基址 | `0x82281000` | `XRDP_RNR_REGS_AG.c:3034-3036`（core0 `0x82280000`, core1 `0x82281000`, core2 `0x82282000`） |
| `RNR_REGS CFG_PC_STS` | `0x8228105c` | `XRDP_AG.h:15765-15771`；bits0..12 CURRENT_PC，bits16..28 PC_RET；raw 与 `<<2` 两种口径都记录 |
| `RNR_REGS CFG_PROFILING_STS` | `0x822810b0` | bits0..12 TRACE_WRITE_PNT；bit13 IDLE_NO_ACTIVE；bits14..17 CURR_THREAD_NUM；bit18 PROFILING_ACTIVE；bit19 TRACE_FIFO_OVERRUN |
| `RNR_REGS CFG_PROFILING_CFG_0` | `0x822810b4` | `drv_rnr_profiling_core_init(1)` 写入的 buffer base/max |
| `RNR_REGS CFG_PROFILING_CFG_1` | `0x822810b8` | wrap/mode/disable_wakeup_log/task/idle_sel/reset/clear；运行中可核对是否与预期一致 |
| `RNR_REGS GLOBAL_CTRL/CPU_WAKEUP` | `0x82281000` / `0x82281004` | 目前 probe 已在 live dump 输出；不是 wake pending 位图，`CPU_WAKEUP.THREAD_NUM` 只是配置字段 |
| core1 trace buffer | `0x82220c00`（`0x82220000+0xc00`） | `rdd_data_structures_auto.c:217-234`（arr[1]=0xc00），p100 日志 VA `0xffff800084220c00` 与之一致；128 entries 需按源码/日志再核 |
| RNR core1 dump 的 Q268 COPY_PD FIFO | `0x82221480`..`0x822214bf` | `RDD_RUNNER_PROFILING_TRACE` 外部；核心表在 RNR_MEM core1（`0x82220000+0x1480`），probe baseline 已读四个 16B slot |
| Q268 UPDATE FIFO | `0x822216c0`..`0x822216df` | RNR_MEM core1 `0x82220000+0x16c0`；8×4B |
| PSRAM_GET_NEXT / CREDIT / SCRATCH / COPY_UPDATE 等 | `0x822213d0`（0x13d0）、`0x822213f0`（0x13f0，3 words）、`0x82220400`（0x400）、`0x82221678`（0x1678，2 words） | 用 baseline/peek 扩展时核对；不要改写这些动态表 |
| RNR core1 CONTEXT（仅 enable 前真值） | `0x82238680`（t13）、`0x82238700`（t14） | RNR core1 CNTXT base `0x82238000`（`XRDP_RNR_CNTXT_AG.c:93-111`）；p113/p116 证实 enable 后读 CNTXT 返回固定 pattern 非真 context，**不要再把运行后 CNTXT 值当 R11/R12** |
| QM PDFIFO_PTR q268（若需用 peek 验证 QM 侧） | `0x82106430` = `0x82100000+0x6000+4*268` | q257=0x82106404、q258=0x82106408；字段 WR[3:0]/RD[11:8]，见 `XRDP_AG.h:1259-1289`；**单位未文档化**，只能看相对变化 |
| QM UPDATE_FIFO_PTR group8 | `0x82106520` = `0x82100000+0x6500+4*8` | group4=0x82106510、group5=0x82106514；WR[8:0]/RD[15:9]；对应 group8（q267/268 的 copy 表，`data_path_init.c:2243-2267`） |
| DQM q268 状态 | 通过现有 `ag_drv_dqm_*_get`（probe `diag_dqm_blocks`/`live dump`） | 基址 `0x82180000`；重点看 tokens_used、global pushed/popped/queued、q268 total_valid/dqm_valid/drop/ne/pr/full；原始寄存器偏移随 RAM_CNT 组织，peek 前先确认地址公式 |

注意：`RNR_REGS` 的 `RR` 物理地址来自 `XRDP_RNR_REGS_AG.c:3034-3036`；`RNR_MEM/RNR_CNTXT` 的物理地址分别来自 `XRDP_RNR_MEM_AG.c:144-162`、`XRDP_RNR_CNTXT_AG.c:93-111`，不要混淆 core1 与 image1 的其他 base（trace buffer 是**core1 的 0x82220c00**，不是 0x82240c00）。

### 3.2 采样窗口内需同时记录的量（建议放进 post 报告表格）

- `rnrtrace baseline[pre]` / `[post]`：`ring0 pkts/irqs`、`ring34 r3/r4`、`feed16 fills`、`q268 total_valid/dqm_valid/drop/ne/pr`、`DQM tokens/pushed/popped/head/tail`、`VIQ28 dest/bb/trgt/credit`、四槽 `0x1480..0x14bf` raw。
- 若 `baseline post` 中 q268 的 DQM pushed 比 pre 增大，说明窗口内确实有 CPU_RX_COPY 流入 q268；若 `q268 total_valid`/`dqm_valid` 从 0 变非 0 还要结合 dump 的时序（可能流量正在处理）。
- `diag_dump` 并发采样：`rnr[1]` 的 `pc_sts/prof_sts`（当前线程、active、overrun、curr_thread）及 q268 DQM、PDFIFO/UPDATE（现有 `live_dump` 会打印）。
- 若 peek.ko 可用，除 live dump 外可独立记录 `0x8228105c/0x822810b0/b4/b8`，以及 `0x82220c00..` 前 2KB 原始 trace buffer（验证 dump 的字段解码；`0x8228105c` 的 raw 和 `<<2` 两种值都保存）。
- 另：`rnr1/2` 的 `wake=3/6` 在 p117/p118 是 `CFG_CPU_WAKEUP.THREAD_NUM` 配置字段，不是 wake pending 位图（`XRDP_RNR_REGS_AG.c:130-142`）；不要把 `wake=6` 当作 t14 正在被唤醒。

### 3.3 区分 t13 停点（blockA 0x1064 / blockB 0x10D8 / 主等待 0x110C / 入口 0xD94）所需采样与判据

以下把任务要求的地址/信号落到“能区分什么”上。**所有值都是读观测，严禁改写**（p87 已证写 `0x13f0` 无效）。

| 观测对象 | 地址/入口 | 已知现场基线 | 期望/判读 |
|---|---|---|---|
| t13 trace（执行事件） | `rnr_trace_ms>0, mode=1, task=13`，dump `pc=` | stage3 post-load 首次实验尚无数据；p104 的 t13 all-FF 不能用于结论 | 若出现 `task=13` 的 ev1/ev2，打印 `pc` 是字节地址（`raw<<2`）。停在 blockA 等待时最可能见 `pc=0x1064/0x1078/0x1080` 邻域；blockB 见 `0x10D8/0x10EC/0x10F4`；主 wait 见 `0x110C`；刚调度/回到入口见 `0xD94` 或 `0x108C/0x1100`。若 dump 是 all-FF，先查窗口流量和 `PROFILING_STS`/`curr_thread`，不要直接当 H1 结论 |
| t13 wakeup log | 同上 `wakeup_log=1`，dump `ev=3` | p100-B `mode=1 task=3` 时 ev3 (`task=0, pc=0x4`) 与 ev1 task3 交替；`wakeup_log=0` 为 ev1/ev2 | `task=13` 配置下若只见 ev3、没有 task13 ev1/ev2，说明有 wakeup 日志但未见 t13 执行；与 t14 对照验证 trace 配置有效。若 ev3 也没有，窗口内无 t13 wake 事件（H1 的“无外部事件”或 H2 的概率增加，需结合 PC/curr_thread） |
| t13 PC / 当前线程 | `RNR_REGS core1 0x8228105c` (`CFG_PC_STS`)、`0x822810b0` (`PROFILING_STS`) | p118 `rnr1 pc_sts=0x044b1b32`（raw pc=0x4fa, ret=0x44b）、`prof_sts=0x0000e000`（curr_thread=3）；p119 live 动态变化 | 只有 `PROFILING_STS.CURR_THREAD_NUM==13 (0xD)` 时 PC 才是 t13 的可靠采样。若 `CURRENT_PC` 为 word 索引，blockA 目标 `0x1064>>2=0x419`、blockB `0x10D8>>2=0x436`、主 wait `0x110C>>2=0x443`、入口 `0xD94>>2=0x365`；若为 byte 则分别 0x1064/0x10D8/0x110C/0xD94。**两种单位都记录，不先假定**（p118 的 `0x4fa` 非 13 线程采样，不能直接归到 t13） |
| trace FIFO/overrun 状态 | `PROFILING_STS` bits0..12 WRITE_PNT、bit18 ACTIVE、bit19 OVERRUN；`CFG_PROFILING_CFG_1@0x822810b8` | 运行时才有意义；p104 stage4 空闲有指针但无事件 | ACTIVE=0 表示 profiling 未真正启动；OVERRUN=1 表示 trace FIFO 被冲垮，结论降级；CFG_1 中 mode/task/wakeup_log/wrap 与 insmod 参数对照。`dump printed=0 all_ff=1` 且 ACTIVE=1 时才是真正“无匹配事件” |
| q268 COPY_PD FIFO | RNR_MEM core1 `0x1480..0x14bf`；q268 的 2 个 slot 是 `0x14a0/0x14b0`（4 个 slot 中后两个） | p116 slot2=`00861085 3c404009 16000844 16004840`、slot3=`00861085 3c400009 15000844 15004840`；raw byte0 bit7 VALID=1；p118 post-lport 仍占满 | VALID 的 PD 存在且不变说明 QM 无空间继续 pop（q268 背压）。若 t13 trace 有执行而 PDFIFO VALID 很快清 0，则 t13 在消费，问题不在 t13 未调度；若 VALID 为 1 且 DQM popped 不涨，配合 trace 判定 t13 停在哪一等待。每槽的 `serial/len/target_mem` 等字段按 `RDD_PROCESSING_RX_DESCRIPTOR_DTS` 大端语义解，不凭 byte 猜 |
| q268 UPDATE FIFO | RNR_MEM core1 `0x16c0..0x16df`（8×4B）；q268 group8 的 UPDATE FIFO | p117 `upd8=0xa05 wr=5 rd=5`；p118 post-lport `upd8=0x0c06 wr=6 rd=6` | 需与 QM/组指针 `QM UPDATE_FIFO_PTR group8 @0x82106520` 同看：wr/rd 相等表示当前无 pending update；t14 已把通知排空过（p118 证实）。 |
| `CPU_RX_COPY_DISPATCHER_CREDIT_TABLE` | `0x822213f0..0x822213fb`（3×4B）+ `0x13fc` TASK_IDX | probe VIQ28 credit=20（p104-p116 恒定）；p112 stock 动态 722/808；probe credit=20 时 `0x13f8` 的循环计数为 `(20-16)&0xfff=4`（bank 编码由固件消费） | 0x13f4/0x13f8 是 credit 镜像/循环计数，**低 credit 本身不等于根因**（p87 强写无效，stock 健康也见低值）。若 t13 PC 在 blockA/B 且与 credit 更新事件同步、`0x13f4` 单调不增/credit 恒 20，才支持“等 credit/credit 通知未到”。重点看 q268 流量窗口内 0x13f0 3 个字是否随 stock 模式变化 |
| `PSRAM_GET_NEXT` scratchpad | `0x822213d0..0x822213df`（16B） | p110/p116/p118 看到全 0；p118 post-lport copy_state 仍为 0 | 全 0 有两种含义：没发 GET_NEXT 或命令/结果已清，**不能单凭 0 判定**。若在 blockA 采样到 `0x13d0` 非 0（命令/NEXT_BN/BUSY/RDY 字段），是 PSRAM GET_NEXT/缓冲链阻塞的直接候选（H3）；可辅助采 SBPM `0x82d2c024/0x82d2c028`（GET_NEXT/GET_NEXT_RPLY 的 BUSY/RDY/NEXT_BN） |
| CPU_RX scratchpad | `0x82220400..0x822205ff`（512B；先看 `0x400..0x41f`） | p116 `0x400..0x430=0` | 若 blockA/B 时 `0x400..` 出现非零握手/命令字段，说明 t13 在该 scratchpad 协议上活动；长期全 0 只表示空闲或未使用，不能排除 |
| `COPY_LOCAL_SCRATCH` / copy scratch | `0x82221678..0x82221687`（2×4B） | p116 `0x1678` 非 0；stock 对照有不同值；p86 早期 diag87 也显示 probe/stock 不同 | 这是 copy 调试/handle 动态 scratch，**不是可静态比对的配置表**；记录其随流量/t13 trace 的变化即可，不把 probe/stock 数值差异直接当根因，不写回 |
| 全局 `various[6]` | probe `diag various[6]`（`xrdp_m3_various_name` id6） | p119 首次 live[timer] `various[6]=2`（`CPU_RX_FEED_RING_CONGESTION`），后续多次=4 | 它说明 feed16 环/回收侧有拥塞或未及时补充，**不等于 q268 的 t13 停点**；若 feed ring 本身把 t13 需要的 buffer 供给拖住，可间接相关，但需同时看 ring0/feed16 的 ridx/widx/fill 与 t13 trace。`various[81]=4 DROP_DISABLED_TX_FLOW` 是独立 TX 根因（见 tx-ds-audit.md），不要混读 |
| q268 DQM/QM 计数 | probe `diag DQM`/`diag_qm_q` 或 `baseline`：q268 total_valid、dqm_valid、drop、not_empty、pop_ready、full、DQM tokens/pushed/popped/queued、QM q268 cfga/cfgb | p118 post-lport q268 pdfifo=0x8 wr8 rd0；DQM tokens 291/293，pushed 250→268，popped 8→16，queued 242→252（期间有其它流量）；p117 q257 8 帧实验 DQM popped+8 | 流量窗口内 `pushed` 必须增长才算有效采样；`popped` 停滞 + `not_empty=1/pop_ready=1` + PDFIFO 满=典型 t13 不消费；若 `popped` 随 `pushed` 增长且 PDFIFO 释放，q268 已经恢复，重点转 t13 之后的表。q268 `full` 可能为 0 但 queued 增长，别只看 full |
| QM PDFIFO/UPDATE 指针（若用 peek） | q268 PDFIFO_PTR `0x82106430`；group8 UPDATE_FIFO_PTR `0x82106520` | p118 未采；p117 只在 probe copystate 看过 `pdfifo=0x8` 等 | PDFIFO WR/RD 变化反映 QM 侧入/出；字段是 word/entry 还是其它单位未文档化，只做相对变化；与 RNR core1 `0x14a0/14b0` 和 `0x16c0` 同窗口采样 |

**区分三处停点的最小组合**：先保证 q268 DQM pushed 在窗口内增长；同时采 `PROFILING_STS.CURR_THREAD_NUM` 和 `CFG_PC_STS`（只在 curr_thread=13 时解释 PC），再采 `0x14a0/0x14b0` VALID、`0x16c0`、`0x13f0..fc`、`0x13d0`、`0x400..41f`。若 trace 直接给出 `task=13` 的 ev1/ev2 PC 在 0x1064 邻域 → blockA；在 0x10D8 邻域 → blockB；在 0x110C/0xD94 → 主等待；若 trace all-FF 且 curr_thread 从未 13 → t13 未被调度/唤醒（此时不能用某张静态表的值反推具体 wait）。

### 3.4 判据矩阵（结合已有 p117/p118 已知态，不先下结论）

| 观察 | 解读 | 下一步 |
|---|---|---|
| pre/post 间 q268 DQM pushed 不增，且 q268 `total_valid/dqm_valid` 不变 | 窗口内没有到达 q268 的新流量；trace all-FF 无效 | 检查 host 发包/lport 链路、host 端口映射；延长等待后重试；不要据此判断 t13 |
| 流量增，trace 出现 `task=13` 的 ev1/ev2 | t13 实际执行；看打印 `pc`：若为 `0x1064/0x108c/0x10d8/0x1100/0x110c` 等 t13 wait/ready 轮询址，指向 t13 等资源；若为 `0xD94` 主调度/其他地址则按固件反汇编继续定位 | 保存原始事件；结合 `baseline pre/post` 的 PDFIFO/UPDATE/credit 与 `PROFILING_STS.CURR_THREAD_NUM`；不要只根据一个 pc 值 |
| 流量增，trace 全 FF，且并发 live dump 的 `CURR_THREAD_NUM` 从未出现 13 | t13 在窗口内没有被调度/唤醒（或唤醒路径未把 t13 放上运行队列）；**不是**“t13 在等待点被极端卡住但仍在调度” | 检查 `CFG_PC_STS`/`PROFILING_STS` 是否 profiler 真启用；用 `task=14` 对照验证 trace 配置；若 t14 有事件而 t13 无，则查 t13 唤醒/credit/PSRAM 路径，并考虑 arm-before-lport 的窗口提前方案 |
| 流量增，mode=1 task13 + wakeup_log=1 只出现 ev3（`task=0, pc=0x4`）而无 task13 的 ev1/ev2 | 有 scheduler wakeup 日志事件但未观察到 t13 执行（需与 t14 对照；p100-B 中 ev3 与 ev1 交替是 task3 的正常模式） | 对照 `wakeup_log=0` 和 task14；记录 ev3 数量与 `CURR_THREAD_NUM`；检查 t13 wake 后的等待点 |
| 流量增，trace 出现 `ev=3` 且 task13 的 ev1 在 t13 入口/主 wait 区间 | 唤醒发生了但 t13 停在某段代码（如果 ev1 只有固定 pc，通常表示 task 被换出时的 PC，不一定是故障点） | 结合反汇编把 `pc` 映射到 t13 各 wait/入口；加长采样或改 wrap=0 保留早期事件 |
| 流量增，trace 显示 t13 正常运行但 q268 仍积压且 `UPDATE 0x16c0` 不推进 | 问题不在 t13 未被调度，而在 t13 之后的 copy 数据路径/credit/PSRAM 语义；应转查 update FIFO 写入端和 BBH/DS，不要继续扩 trace | 保留此分支，转查 t13 下游表项 |

## 4. 对首轮失败/空 trace 的补采顺序

1. 先确认 `q268 DQM pushed` 在阻塞窗口内确实增长，且 `rnrtrace baseline[pre]/[post]` 的 q268 字段有变化；空窗口不解释。
2. 读 `CFG_PROFILING_CFG_1`（0x822810b8）确认 `mode=1`、`task=13`、`wrap=1`、`disable_wakeup_log=0`；读 `PROFILING_STS`（0x822810b0）确认 `PROFILING_ACTIVE=1`、`CURR_THREAD_NUM`、`OVERRUN`。
3. 核对 `RDD_TRACE_EVENT` 事件解码：如果 trace buffer 有非 FF 数据但 probe dump 打印异常，先直接用 peek 取 0x82220c00 起步的 128×16B 原始数据按 `RDD_TRACE_EVENT_DTS` 手工解码；不要凭 `acc` 字段名判断。
4. 用 `task=14` 做同样的 post-stage3 触发，确认 trace 配置和 dump 路径能抓到 t14；再与 task=13 对比。
5. 如果 post-stage3 窗口 t13 一直没有任何 trace，而 p117/p118 显示加载后 q268 持续增长和 t13 零执行吻合，则问题已可定位为“t13 没被唤醒/调度”，再决定是否实现 arm/stop 或强制 wakeup 调试；不需要先把 run_stage3 改成阻塞式 trace。

## 5. 变更边界与未决项

- 本报告不改 probe 源码、不生成/不加载 ko、不碰板卡/串口/TFTP；等待 wired p120 合并时由 lead 决定是否采纳 2.1/2.2 的 patch。
- 行号基准已注明；如果合并后 `xrdp_m3_rnr_trace_run` 行号改变，按函数名定位插入，不按旧行号硬改。
- `CFG_PC_STS` 的 raw/shift 单位、`XRD_RNR_TRACE` 事件中 `ev=3` 的具体硬件语义，以及 trace buffer 的完整 128 项大小，均建议在首次实验带回日志后核对；本方案已用 raw/`<<2` 双写和“仅作为佐证”方式避免过度解释。
