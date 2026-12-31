# M8 hwaccel p213 results (read-only RNR DMEM probe)

- 目的：只读探针，验证 fw4 命中后动作分派所依赖的 `FLOW_BASED_ACTION_PTR_TABLE`、
  TCAM 命令指针、DMEM flag（0x1bf9）、TX_FLOW 等是否被 host 初始化（H7 假设）。
- 改动：仅 debugfs 新增只读 `rnr_dmem`（0444），**无硬件写操作**；版本
  `m3-2026-12-31-p213`；其余参数/overlay/行为与 p210/p211 完全一致。
- 读取方式：`cat /sys/kernel/debug/xrdp_m3/rnr_dmem`
  （文件为 0444 只读，不支持 `echo ... >` 选择地址；`cat` 固定输出 core 4/5/6 全部关注窗口）。
- 输出格式：
  ```
  xrdp_m3: dmem fixed cores=4,5,6 ranges=1fc0:22,1e00:22,1bf8:3,1280:20,2200:20,1be8:8 (base=rdp_runner_core_addr[core])
  xrdp_m3: dmem core=4 addr=0x1fc0 len=34: xx xx ...
  ```
  每个 core 依次输出：`0x1fc0..0x1fe1`（FLOW_BASED_ACTION_PTR_TABLE，17×u16，
  **大端 u16**，entry[16] 期望 `24 50` 即 0x2450；`50 24` 小端读为 0x5024 是 NOP 填充）、`0x1e00..0x1e21`（TCAM_IC_CMD_TABLE 指针）、
  `0x1bf8..0x1bfa`（DMEM 0x1bf9 分支标志）、`0x1280..0x129f`、`0x2200..0x221f`
  （TX_FLOW 前 32 项）、`0x1be8..0x1bef`。每行 16 进制字节与 readb 顺序一致；动作表/0x1be8
  等固件表项按**大端 u16** 解读（`hi<<8 | lo`），TX_FLOW 为逐字节索引（非 u16）。
- 安全护栏：`core < GROUPED_EN_SEGMENTS_NUM(16)`，`rdp_runner_core_addr[core] != 0` 且
  `>= ctx.xrdp_virt`，否则该 core 打印 `core unmapped`；只调用 `readb()`，不写寄存器/内存。
- 判读：
  - 若 core 4/5/6 的 `0x1fc0` 表全 0 或 entry[16] ≠ 0x2450 → H7 坐实（rdd_actions_proj_init
    未写入数据核）。
  - 若 0x1fc0 表正常 → 转查 0x1bf9 标志、0x1e00 表指针与 0x2200 TX_FLOW 内容。
- 产物（`port/owrt-test/`，已拷 `/mnt/c/tftproot/` 与路由器 `192.168.6.2:/tmp/tftp/`）：
  - `k618p213.elf` 43,425,800 B md5 `b48c64ace415346f9cea6aad607c5a20`
    sha256 `0de8816b291789c933ce3159f2f7ae7492fd656bfc0b0fe0ec277809dbe2feb5`
  - `k618p213.dtb` 7661 B md5 `3e9ecab17c3cfdecfec12f151f0342bc`
    sha256 `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5`
  - embedded ko: `xrdp_m3_probe.p213.ko` 1,788,568 B sha256
    `1186ce45fb7235b2fee4aba0aceb48d90759103d102b6fc300df49b30d2bb075`
  - overlay 与 p210/p211 相同（`e5_enable=1 ffc=1 def_flow_mode=1 def_flow_sel=0 ... e5_dir=1 e5_3tup=1`）。
- 板测建议：overlay 同 p210；先 `cat rnr_dmem > /tmp/dmem.txt`，抓 dmesg 中
  `xrdp_m3: dmem` 全部行；无其他行为变化，预期 0 Oops。
- 未决/风险：唤醒/读 RNR 内存仅读取映射窗口；若 RNR core 已掉电/未 remap，会显示 unmapped
  而不是崩溃。0x1e00 窗口名按 lead 给定位置读取，语义待对照固件确认。
