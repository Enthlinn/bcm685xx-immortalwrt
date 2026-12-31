# SBPM / PSRAM 与 CPU_RX_COPY(t13/t14) 离线分析（task-60）

日期：2026-12-24。范围：只读离线分析；未修改业务源码、ko、内核或板卡。所有相对路径以 `/home/enthlinn/BGW320` 为根。

## 0. 结论摘要

1. **SBPM 不是“PSRAM 内存本身”**。`SBPM` 在源码中是位于 `0x82d2c000` 的硬件管理块，核心对象是 **BN（buffer number）** 的分配/释放/连接/取下一个缓冲以及空闲链表管理；字段描述明确写有 “maximal total number of BNs in SBPM”、“BN counter for allocated BNs”、“Next BN”等。它是否管理 PSRAM 中的物理包缓冲，源码中**没有直接地址映射证据**，只能推断为硬件包缓冲编号（BN）池/管理器（见 §2.1）。
2. **p112 stock 的 SBPM raw dump 看起来是健康的，不能作为 probe CPU_RX_COPY 停滞的直接故障证据**：`INIT_FREE_LIST RDY=1, BSY=0`；`UG_STATUS=0x3`（UG0/UG1 ACK，EXCL 高/低状态均 0）；当前已分配 `GL_BAC=UG0_BAC=0x80(128)`、`UG1_BAC=0`，历史最大 `UG0_BAC_MAX=136`、`UG1_BAC_MAX=8`，远低于 UG0/UG1/全局阈值与 exclusive 阈值；UG0/UG1 阈值与 `sbpm_init()` 行为一致（见 §3）。
3. **stock 与 probe 的 SBPM 主机初始化路径基本一致**。`data_path_init` 的 `sbpm_init` 源码在 `port/rdpa-core` 与 `port/xrdp/gen-src` 中对 `ag_drv_sbpm_*` 的调用一致；最大差异是 probe 给 `rdp_block_enable()` 的 SBPM `RDY` 轮询加了 5000 次上限，stock 为无超时死等（见 §4）。p110 probe 日志 `sbpm_init rc=0`、`rdp_block_enable rc=0`，说明 probe 至少通过了该初始化。
4. **PSRAM 门控存在未决异常**：probe 日志把 `0x8268000c` 从 0 改为 `0xc801` 并读回 `0xc801`；但 p112 stock 用 `peek` 读 `0x82680000` 与 `0x82600000` 返回**完全相同的数据字**，且 `0x8268000c` 为 `0x353a3061` 而不是 `0xc801`。因此要么 `0x82680000` 在 CPU 物理地址窗口上回卷/别名到 `0x82600000` 数据，要么 stock 没真正写入该门控；现有证据**不能证明 probe 的 PSRAM 门控“已修好”**，且 probe 的 RMW 有写到 PSRAM 数据区（offset 0xc）的风险（见 §5）。
5. **优先级判断**：若 probe 仍停滞，先验证/停止 `0x8268000c` PSRAM 门控写入（P0，风险最高且已有别名异常）；其次抓 probe 运行时 SBPM 寄存器快照与发送流量前后的 BAC/UG_STATUS（P1）；最后再检查 SP51 的 `UG_MAP_HIGH bit19` 与 UG 映射（P2，当前 p112 值可解释为 CFE 既有配置）。SBPM 初始化缺失目前证据不足。

## 1. 证据文件与 SHA-256

| 文件 | SHA-256 |
|---|---|
| `port/rdpa-core/rdp_subsystem/data_path_init.c` | `8d8f4c22e0afa116d3824fa4394b494d1b52f95c3f6c02789bf49405225cb147` |
| `port/rdpa-core/rdp_subsystem/rdp_drv_sbpm.c` | `9215407416d0cb0f9f86d68dae973befcdaf6ce4549a9081e1da854fed94984c` |
| `port/rdpa-core/rdp_subsystem/rdp_drv_sbpm.h` | `1483d6a23a7e03c746f4bfa7a9b1532c6e14ac1472a8d4ae7f05a070b62f30dd` |
| `port/rdpa-core/rdp_subsystem/xrdp_drv_sbpm_ag.c` | `3cc86e646796e809f682346f0fbf021a7bd97d08c96a5eb98508422bbe5fa182` |
| `port/rdpa-core/rdp_subsystem/XRDP_SBPM_AG.c` | `a548b108b1f182b6fe3d7f60a239588ffbde345add96b719a4c71b8868389a72` |
| `port/rdpa-core/rdp_subsystem/XRDP_AG.h` | `b755cab6522d7edf74466e3ef1301f8499ffb984acf1ba82edcd169672427776` |
| `port/rdpa-core/rdp_subsystem/rdp_drv_bbh_rx.c` | `13e6ec94ff45afe9708b0ad71c7ac5b7eebf63e7606f26619200295bb5bbf328` |
| `port/rdpa-core/rdp_subsystem/rdp_platform.h` | `2bc0034c07ec6bb06be7a6e2e6c7b12e17c3af54bea0cdb54ea7a98204007cb7` |
| `port/rdpa-core/rdd/rdd_init.c` | `9ec483f4e45230be4f0a3c8867c43b428d3fbc354583b04a37b430a907effa08` |
| `port/rdpa-core/rdd/rdd_data_structures_auto.c` | `039e011fcaec18b60c04091033c0f42023ef1238137d25488516460b74fa9482` |
| `port/rdpa-core/rdd/rdd_data_structures_auto.h` | `330bf6c16757b4dd7acbbca2bf877cdeefa2d37122c20f97a986d16f50c213ba` |
| `port/rdpa-core/rdd/rdd_runner_defs_auto.h` | `f5a726ae6cc7769fbbf3d84192e4e0b85bdb16b972db3ef0ed30ad804e529aba` |
| `port/rdpa-core/rdd/rdd_runner_1_labels.h` | `2cad491e717521ccb05a2a71c382db8d00ea351653acff653e68a2ed2187406d` |
| `port/rdpa-core/rdpa/rdpa_system_ex.c` | `4d4368628484ba1ea1f771510d144bc1c5f60a4849cbb015f45d60566e4f44bd` |
| `port/xrdp/xrdp_m3_probe_main.c` | `4674db4be7230849298a9647eb7a9dc1f79084c7047e9b275f1cb33a0cb34a14` |
| `port/owrt-test/logs/p110-a-m3-full.txt` | `9a0264adfe8ea5a7a422bfef25c546ba120b43ebfb472484b1285850d11e21b3` |
| `port/owrt-test/logs/p112-stock-sbpm.txt` | `5a61ec9b0e16e42dc1da59dc3f23a8ff260024f125e5b15462fdb27d4459decb` |
| `port/owrt-test/logs/p112-stock-sbpm-3a0.txt` | `8152192144ce633f75be9e80a68219316f1926c3da094c234283aef63f905058` |
| `port/owrt-test/logs/p112-stock-psram.txt` | `cb9a16114f76ab5eeb294c10cb50b6d3a658138238e931d7c6fb4bde39e968fb` |
| `port/owrt-test/logs/p112-stock-psramregs.txt` | `4ba6967ed8ca16b9e3e68a5f33cfeba5cbbdef1822bccbbc2725a02124c251a6` |
| `port/owrt-test/logs/p112-sbpm-supplement.txt` | `3a8066155b3129c5cee05f7d84e99a4a30d75d83ada118f32a5481810f7f6be3` |
| `port/owrt-test/logs/board-p112stock2.log` | `debfd67e1e70266e33a1716ff2b36cc4e4798d582ffdd7ac0cef6bc4babdc54a` |

补充：p112 的 SBPM 原始 dump 重读：`p112-stock-sbpm-3a0.txt` 覆盖了原抓取中 tty echo 干扰的 `+3a0` 行；`p112-sbpm-supplement.txt` 明确记录 p111 probe 的 SBPM/PSRAM 读取**没有采集到**（p111 会话已结束，之后板子被 TFTP 启动到 stock p112），因此**不存在 p111-probe-sbpm.txt**。

## 2. SBPM 是什么资源

### 2.1 定位（事实与推断）

- **事实**：SBPM 寄存器块基址在驱动数组中为 `0x82d2c000`（`XRDP_SBPM_AG.c:5584` 附近 `SBPM_ADDRS[]`）；源码中 `SBPM_BASE_ADDRESS=0`、`SBPM_INIT_OFFSET=0xfff`（`rdp_platform.h:53-54`）。
- **事实**：SBPM 寄存器包含 `INIT_FREE_LIST`、`BN_ALLOC`/`BN_ALLOC_RPLY`、`BN_FREE_WITH_CONTXT_LOW/HIGH`、`BN_CONNECT`、`GET_NEXT`、`UG0/UG1_TRSH`、`UG0/UG1_BAC`、`GL_BAC`、`UG_STATUS`、`SP_BBH`/`SP_RNR`、`UG_MAP` 等（`XRDP_AG.h:16934-17070`）。字段描述：`GL_BAT = maximal total number of BNs in SBPM`；`UG_BAT = Current UG Threshold for Allocated BN`；`UG0_BAC = UG0 counter for allocated BNs`；`GL_BAC = Global BN counter`；`GET_NEXT_RPLY_NEXT_BN = Next BN - reply of Get_next command`（`XRDP_SBPM_AG.c` 字段定义）。
- **推断（非源码明证）**：SBPM 是“BN（buffer number）空闲链表 + 分配/释放阈值/用户组管理器”，服务于 BBH/RNR 等硬件数据路径的包缓冲编号管理。**没有找到 SBPM 直接对应 “PSRAM 包缓冲池” 的源码地址映射**；`PSRAM` 是另一个寄存器/内存块（`0x82600000`，`XRDP_PSRAM_AG.c:3063`），二者在源码中由独立的 `PSRAM`、`SBPM` 两个 RU 块访问。把 SBPM 称作“PSRAM 包缓冲池”目前属于**猜测**，不能作为故障定位前提。

### 2.2 寄存器偏移与位域（事实，来自 `XRDP_AG.h` / `XRDP_SBPM_AG.c`）

| 偏移 | 寄存器 | 关键位域 |
|---|---|---|
| `0x000` | `INIT_FREE_LIST` | `BASE_ADDR[13:0]`（0x3fff）、`OFFSET[27:14]`（0x0fffc000）、`BSY` bit30（0x40000000）、`RDY` bit31（0x80000000）；`XRDP_AG.h:9598-9621` |
| `0x004` | `BN_ALLOC` | `SA`（可代表其他端口分配） |
| `0x008` | `BN_ALLOC_RPLY` | ALLOC_BN_VALID/ALLOC_BN/ACK/NACK/EXCL_HIGH/EXCL_LOW/BUSY/RDY |
| `0x00c/0x010` | `BN_FREE_WITH_CONTXT_LOW/HIGH` | HEAD_BN、SA |
| `0x014` | `MCST_INC` | 组播计数增量 |
| `0x01c` | `BN_CONNECT` | BN、ACK_REQ、POINTED_BN 等 |
| `0x024/0x028` | `GET_NEXT` / `GET_NEXT_RPLY` | BN；NEXT_BN、BN_NULL、MCNT_VAL、BUSY、RDY |
| `0x02c` | `SBPM_CLK_GATE_CNTRL` | bypass/timer/keep_alive 等位域 |
| `0x038/0x03c/0x040` | `BN_FREE_WITHOUT_CONTXT`、其 RPLY、`BN_FREE_WITH_CONTXT_RPLY` | 释放 |
| `0x04c` | `SBPM_GL_TRSH` | `GL_BAT[13:0]`、`GL_BAH[29:16]` |
| `0x050` | `SBPM_UG0_TRSH` | `UG_BAT[13:0]`、`UG_BAH[29:16]` |
| `0x054` | `SBPM_UG1_TRSH` | 同上 |
| `0x074` | `SBPM_DBG` | debug |
| `0x078/0x07c` | `SBPM_UG0_BAC` / `UG1_BAC` | 当前 UG 已分配 BN 计数（14-bit） |
| `0x098` | `SBPM_GL_BAC` | 全局当前已分配 BN 计数 |
| `0x09c` | `UG0_EXCL_HIGH_TRSH` | `EXCLT[13:0]`、`EXCLH[29:16]` |
| `0x100` | `UG1_EXCL_HIGH_TRSH` | 同上 |
| `0x104` | `UG0_EXCL_LOW_TRSH` | 同上 |
| `0x108` | `UG1_EXCL_LOW_TRSH` | 同上 |
| `0x11c` | `SBPM_UG_STATUS` | `UG_ACK_STTS[1:0]`（1=ACK,0=NACK）；`UG_EXCL_HIGH_STTS[17:16]`；`UG_EXCL_LOW_STTS[19:18]`（`XRDP_AG.h:10179-10194`） |
| `0x17c/0x180` | `SP_BBH_LOW/HIGH` | bit i=1 表示 SP i 属于 BBH |
| `0x184/0x188` | `SP_RNR_LOW/HIGH` | bit i=1 表示 SP i 属于 Runner |
| `0x18c/0x190` | `UG_MAP_LOW/HIGH` | bit i 映射 SP i 到 UG0/UG1；`XRDP_AG.h:10424-10426` mask 32-bit |
| `0x194/0x198` | `NACK_MASK_LOW/HIGH` | NACK 掩码 |
| `0x19c/0x1a0` | `EXCL_MASK_LOW/HIGH` | exclusive 掩码 |
| `0x1a4/0x1a8` | `RADDR_DECODER` / `WR_DATA` | 调试读写 |
| `0x1ac` | `UG_BAC_MAX` | `UG0BACMAX[13:0]`、`UG1BACMAX[27:14]`（`XRDP_AG.h:10479-10486`） |
| `0x1b0` | `SPARE` | — |

### 2.3 谁分配/释放

**事实**：
- 主机驱动在 `sbpm_init()`（`data_path_init.c:761-794`）只做：初始化 free list（`base=0, offset=0xfff`）、读改写 UG0/UG1 阈值、设置 UG0/UG1 `EXCL_LOW` 阈值。没有看到主机在正常初始化中主动执行 `BN_ALLOC`/`BN_FREE` 命令。
- `rdp_block_enable()`（`data_path_init.c:2288-2320`）先循环读 `INIT_FREE_LIST` 的 `RDY` 位，再设置 BBH/XLIF 等块；也就是说它先等 SBPM free-list 初始化完成。
- BBH_RX 配置使用 SBPM：`data_path_init.c:479 cfg.sbpm_bb_id = BB_ID_SBPM`（`BB_ID_SBPM=48`，`rdd_data_structures_auto.h:8927`），`data_path_init.c:547 cfg.max_otf_sbpm = DRV_BBH_RX_MAXIMUM_OTF_SBPM_REQUESTS_DEFAULT_VAL`，写入路径在 `rdp_drv_bbh_rx.c:116,141`（`dispatcher_sbpm_bb_id_set`、`sbpmcfg_set`）。p110 DIAG 实测 8 个 BBH_RX 均 `sbpmen=1 sbpm_bb=48 disp_bb=18`（`p110-a-m3-full.txt:581-588` 附近）。
- 其余分配/释放动作发生在 SBPM 硬件/固件侧（BN_ALLOC/BN_FREE/GET_NEXT 等命令），主机侧源码未直接操作这些命令；runner 的 CPU_RX_COPY 微码无 C 源码可读，只有固件镜像，因此“t13/t14 内部如何调用 SBPM”属于**推断**。

**推断**：BBH_RX 在收包时通过 SBPM 分配 BN（使用 `sbpm_bb_id=48`），把包描述符送 dispatcher 并按队列/组路由到 Runner（CPU_RX_COPY 为 image1/t13/t14 等）；因此 SBPM 是 CPU_RX_COPY 的上游缓冲编号供应者。若 SBPM 不能分配（RDY=0、NACK、exclusive/阈值触发），BBH_RX 会在包到达阶段受阻，t13/t14 就不会收到 wakeup，表现为 host 端“所有初始化 rc=0 但无 trace/无包”。

## 3. p112 sbpm raw dump 判读

数据：`p112-stock-sbpm.txt:10-38`（`pa=0x82d2c000 words=256`，sha256 `5a61ec9b...`）。以下“值”均直接来自 raw dump；语义按字段描述解释。

| 偏移 | p112 值 | 判读 |
|---|---|---|
| `0x000` | `0x83ffc000` | `BASE_ADDR=0`，`OFFSET=0xfff`（`0xfff<<14=0x03ffc000`），`BSY=0`，`RDY=1` → free list 已就绪，正常 |
| `0x04c` | `0x00140fff` | `GL_BAT=0xfff=4095`（BN 总数上限），`GL_BAH=0x14=20`；hyst 合理 |
| `0x050` | `0x001403ff` | `UG_BAT=0x3ff=1023`，`UG_BAH=0x14=20` |
| `0x054` | `0x00140c00` | `UG_BAT=0xc00=3072`，`UG_BAH=0x14=20`（任务指定检查项） |
| `0x078` | `0x80` | `UG0_BAC=128` 当前已分配 BN |
| `0x07c` | `0x00000000` | `UG1_BAC=0` |
| `0x098` | `0x00000080` | `GL_BAC=128`（全局当前已分配 BN） |
| `0x09c` | `0x001403c0` | `UG0_EXCL_HIGH`: `EXCLT=0x3c0=960`，`EXCLH=0x14=20` |
| `0x100` | `0x00140b80` | `UG1_EXCL_HIGH`: `EXCLT=0xb80=2944`，`EXCLH=0x14=20` |
| `0x104` | `0x00140320` | `UG0_EXCL_LOW`: `EXCLT=0x320=800`，`EXCLH=0x14=20`（任务指定检查项） |
| `0x108` | `0x00140800` | `UG1_EXCL_LOW`: `EXCLT=0x800=2048`，`EXCLH=0x14=20` |
| `0x11c` | `0x00000003` | `UG_ACK_STTS=0x3` → UG0/UG1 均 ACK；`EXCL_HIGH_STTS=0`、`EXCL_LOW_STTS=0` → 无 exclusive 状态 |
| `0x150`/`0x154` | `0x03e00000` / `0x0820fc40` | `SBPM_DBG_VEC0/1`；仅记录原始值，未进一步解码 |
| `0x17c` | `0x90000000` | `SP_BBH_LOW`: bit28、bit31 对应的 SP（SP28、SP31）属于 BBH |
| `0x180` | `0x00187fff` | `SP_BBH_HIGH`: bit0..14（SP32..46）、bit19（SP51）、bit20（SP52）属于 BBH |
| `0x184` | `0x0000ffff` | `SP_RNR_LOW`: SP0..15 属于 Runner（任务指定检查项） |
| `0x188` | `0x00000000` | `SP_RNR_HIGH=0`：SP16+ 无 Runner（任务指定检查项） |
| `0x18c` | `0x7ffb0000` | `UG_MAP_LOW`，与默认常量 `0x7ffb0000` 相同（任务指定检查项） |
| `0x190` | `0xfff7d555` | `UG_MAP_HIGH`，默认常量 `0xffffd555`（`rdp_drv_sbpm.h:39`）仅 bit19 不同：默认 bit19=1，p112=0（即 SP51）；`SP_BBH_HIGH` 中 SP51 确实为 BBH（任务指定检查项） |
| `0x194`/`0x198` | `0`/`0` | `NACK_MASK` 全 0 |
| `0x19c`/`0x1a0` | `0x20040000` / `0x00000000` | `EXCL_MASK` 低/高；当前无 NACK/EXCL 状态触发（状态在 `0x11c`） |
| `0x1ac` | `0x00020088` | `UG0_BAC_MAX=0x88=136`，`UG1_BAC_MAX=(0x20088>>14)=8` → 历史最大分配分别 136/8，从未接近阈值 |
| `0x02c` | `0x0f200f01` | `SBPM_CLK_GATE_CNTRL`：bypass=1、timer=15（0x0f）等；与 p110 中其它块旧值 `0xf200f01` 同族。probe 日志没有写 SBPM clkgate；此值看起来是 CFE/默认值 |

其余大量 `deadbeef` 位于未实现/保留地址，属于该芯片寄存器空间的 unmapped 读值，**不能**据此判定故障（p112-sbpm-supplement 也确认 `+3a0..+3df` 重读仍全是 `deadbeef`）。

### 3.1 p112 判据与健康结论

- **健康判据（p112 全满足）**：
  1. `INIT_FREE_LIST.RDY=1 && BSY=0`，base/offset 为 0/0xfff；
  2. `UG_STATUS[1:0]=3`（UG0、UG1 均 ACK），`UG_STATUS[19:16]=0`（无 high/low exclusive 状态）；
  3. `NACK_MASK=0`；
  4. `GL_BAC << GL_BAT`，`UG0_BAC << UG0_TRSH/EXCL_HIGH`，`UG1_BAC << UG1_TRSH/EXCL_HIGH`；p112 当前 128/0，历史最大 136/8；
  5. UG0/UG1 low/high 阈值单调关系成立：UG0 `excl_low=800 < excl_high=960 < UG_BAT=1023`，UG1 `excl_low=2048 < excl_high=2944 < UG_BAT=3072`；差值/迟滞满足 20；
  6. `SBPM_CLK_GATE_CNTRL` bypass=1（若该位解读正确），时钟不被门控关闭。
- **异常判据（p112 未触发，但未来 probe 需检查）**：
  1. `INIT_FREE_LIST.RDY=0` 或 `BSY=1`：free list 启动未完成。probe 会轮询 5000×200us 后返回 `BDMF_ERR_INTERNAL`；stock 原代码无超时会一直等；
  2. `UG_STATUS` bit0=0（UG0 NACK）或 bit1=0（UG1 NACK），或 `EXCL_HIGH_STTS`/`EXCL_LOW_STTS` 有 bit 置 1：对应 UG 已进入 NACK/exclusive，需结合 `EXCL_MASK`、`NACK_MASK` 和 `GL_BAC/UGx_BAC` 判定；
  3. `UGx_BAC >= UGx_EXCL_HIGH`（或 ≥ `UG_BAT`）或 `GL_BAC >= GL_BAT`：BN 接近/达到阈值，BBH_RX 新分配会被限流或拒绝；
  4. `UG_BAC_MAX` 接近阈值：说明历史已经逼近过；当前 p112 最大仅 136/8，远未逼近。
- **p112 verdict**：SBPM 初始化、阈值、UG 映射与计数均无明显异常，**不支持“SBPM 资源耗尽/未初始化导致 probe 停滞”的结论**。p112 的 `UG_MAP_HIGH bit19=0` 与默认初始化常量不同，但 `sbpm_init` 并不调用 `drv_sbpm_default_val_init`（该函数只在 `#ifdef RDP_SIM` 下被调用），所以这个值来自 CFE/先前固件配置；而且 SP51 同时是 BBH（`SP_BBH_HIGH`），p112 `UG_ACK_STTS=3` 表明当前无 NACK。不能仅凭与默认常量不同判定故障。

## 4. stock 与 probe 的 SBPM 初始化路径对比

**事实（源码）**：
- `sbpm_init`（stock：`data_path_init.c:761-794`；probe gen-src：`port/xrdp/gen-src/rdp_subsystem/data_path_init.c:763-796` 附近，行号差为 probe 注释/补丁导致）均执行：
  1. `ag_drv_sbpm_regs_init_free_list_set(SBPM_BASE_ADDRESS=0, SBPM_INIT_OFFSET=0xfff, 0, 0)`；
  2. `drv_sbpm_thr_ug0_get(&thr_ug)`，设置 `thr_ug.excl_low_thr = 900`，`drv_sbpm_thr_ug0_set()`；
  3. 无条件 `ag_drv_sbpm_regs_sbpm_ug0_excl_low_trsh_set(0x320, 0x14)`（所以 UG0 low 最终为 800，而不是 900）；
  4. `#ifndef _CFE_` 下 `drv_sbpm_thr_ug1_get()`，设 `excl_low_thr=0x800`、`excl_low_hyst=0x14`，`drv_sbpm_thr_ug1_set()`；
  5. `#ifdef RDP_SIM` 才调用 `drv_sbpm_default_val_init()`。
- `drv_sbpm_thr_ug0_get/set` 是对 UG0_TRSH/EXCL_HIGH/EXCL_LOW 的 RMW：读取时把 `bn_thr/bn_hyst/excl_high_*/excl_low_*` 填入，写回全部字段。`drv_sbpm_thr_ug1_get` 读 UG1 寄存器但用 UG0 字段描述符提取（位布局一致），`drv_sbpm_thr_ug1_set` 把 UG0 布局写回 UG1。故 stock/probe 的 `sbpm_init` 都**保留** CFE 的 `UG0/UG1_TRSH`、`EXCL_HIGH`，只重写 `EXCL_LOW` 为 0x320/0x800 及 hyst 0x14。这与 p112 完全吻合：UG0_TRSH=0x1403ff、UG1_TRSH=0x140c00、UG0_EXCL_HIGH=0x1403c0、UG1_EXCL_HIGH=0x140b80 都不是 `sbpm_init` 重写的数值，而是 CFE 遗留被 RMW 保留；`UG0_EXCL_LOW=0x140320`、`UG1_EXCL_LOW=0x140800` 正是 `sbpm_init` 写入值。
- **probe 仅有一处代码差异**：`rdp_block_enable()`（stock `data_path_init.c:2288-2320`；probe `gen-src/.../data_path_init.c:2290-2320`）在 `#ifndef RDP_SIM` 的 SBPM RDY 轮询上，probe 加了 `sbpm_polls++ < 5000` 上限（每轮 `xrdp_usleep(200)`），超时返回 `BDMF_ERR_INTERNAL`；stock 没有超时。
- **p110 probe 实测**：`p110-a-m3-full.txt:128` `bgw-rnr: init chain sbpm_init rc=0`，`:136` `rdp_block_enable rc=0`，data_path_init 从 `258.361073` 到 `258.390285` 约 29ms 完成；没有 SBPM 初始化超时迹象。

**结论**：SBPM 主机初始化不缺项；stock/probe 都调用同一组函数（probe 源码来自 stock 逐文件一致，仅多轮询上限），p110 也证明 probe 的 SBPM init 返回 0。若 probe 在其它机器/状态下 RDY 卡住，probe 会比 stock 更早失败退出，而不是静默卡死。

## 5. PSRAM 内存 / 门控与 `0x8268000c` 异常

**事实**：
- PSRAM 寄存器块基址 `PSRAM_ADDRS[] = {0x82600000}`（`XRDP_PSRAM_AG.c:3063`）；`CLK_GATE_CNTRL` 偏移 `0x8000c`（`XRDP_AG.h:16103`），即驱动访问地址为 `0x8268000c`；`MEMORY_DATA` 偏移 0，`RAM_CNT=0x4e1f`（`XRDP_AG.h:16095-16100`）。
- stock 有 `drv_psram_config_clock_autogate`（`rdp_drv_psram.c:32-42`）和 `system_attr_clock_gate_write` 调用链；`rdpa_system_ex.c:270-318` 在 `system_post_init_ex` 中（非 BCM63158）设置 `auto_gate=0` 并调用 `system_attr_clock_gate_write`。stock 反汇编 `system_attr_clock_gate_write` @0x39aa0 有 7 个 CALL26 relocation，分别对应 bbh_tx/bbh_rx/bac_if/rnr/qm/dis/psram 的 `*_config_clock_autogate`（psram @0x71ea0），其中 psram 写入值按反汇编为 `w1=-0x38`（低字节 timer 0xC8）与 bypass=1 组合，理论为 `0xc801`。
- probe 日志 `xrdp_m3: clkgate psram @0x8268000c old=0x0 new=0xc801 rb=0xc801` 来自 `xrdp_m3_cg_rmw`（`port/xrdp/xrdp_m3_probe_main.c:5428-5443`，`ioremap(base+off,4)` 后 `readl`/`writel`/`readl`）；p110 所有其它块 clkgate 也由该函数 RMW。
- 但 p112 stock `peek`：
  - `0x82600000` words=16 首 8 字：`39303432 3261383a 38613a38 353a3061 00013635 1600005e 5c1ae000 0008a624`（`p112-stock-psram.txt:9-12`，baseline `pa=0x82600000`）。
  - `0x82680000` words=8 返回**完全相同**的 8 个字（`p112-stock-psramregs.txt:9-10`，`pa=0x82680000`）。
  - 若 `0x8268000c` 是该窗口的 `SBPM_CLK_GATE` 寄存器，stock 读取值应为门控寄存器值（`0x0f...` 或 `0xc801`），但实测 `0x8268000c` 是 `0x353a3061`（与 `0x8260000c` 相同）。

**推断/未决**：
1. `0x82680000` 可能没有独立寄存器地址译码，而是 `0x82600000` 的别名/回卷窗口；那么 probe 的 `0x8268000c` 写入会落到 PSRAM 数据区 offset 0xc，**可能破坏包缓冲内容**，而非设置门控。
2. 或者 PSRAM 门控寄存器只在特定时钟/复位/映射条件下可访问，stock 的 `system_post_init_ex` 路径在该板未真正写入 `0x8268000c`；但 raw peek 也无法证明 stock 的门控值。
3. 因此 **不能凭 p110 的 `rb=0xc801` 声称“PSRAM 门控已修好”**。需要 probe 读回与 stock 对照，或通过驱动/BDMF CLI 而非裸物理窗口读取门控。

**对 CPU_RX_COPY 的潜在影响（推断）**：若 probe 写 `0x8268000c` 实际覆盖 `0x8260000c` 的 PSRAM 数据，且该区域存放包缓冲/描述符，则 CPU_RX_COPY 路径（依赖 PSRAM 包数据）可能出现数据损坏或取不到有效包。这比“门控没开”更危险，应在任何其它软件调整前优先排除。

## 6. 与 CPU_RX_COPY / QM group8 / RNR t13/t14 的关系

- **事实**：`rdd_init.c:569-579` 为 t13/t14 配置 runner 上下文：t13 `R16=cpu_rx_copy_wakeup_request<<16(0xD94<<16)`、`R14=0x400|(0x13d0<<16)`、`R12=0`、`R11=0x1480|(0x13f0<<16)`；t14 `R16=0xd5c<<16`、`R12=(13<<4)+9`、`R11=0x16c0`。这些是 runner 上下文/代码标签（`rdd_runner_1_labels.h:32-35` 的 `image_1_cpu_rx_copy_wakeup_request=0xD94` 等），**不是 host 在 image1 数据内存中写入的字段**（与既有 `cfe-ref.md:131` 警告一致）。
- **事实**：`data_path_init.c:1544-1548` 配置 VIQ28 CPU_RX_COPY dispatcher credit（引 `IMAGE_1_CPU_RX_COPY_DISPATCHER_CREDIT_TABLE_ADDRESS>>3 | thread13<<12`）；`:2085-2096` 配置/使能 q267/q268；`:2239-2262` 配置 QM group8（start=267/end=268、PD FIFO `0x1480>>3`、rnr_task=t14、upd FIFO `0x16c0>>3`、`rnr_bb_id=get_runner_idx(cpu_rx_runner_image)=1`）。
- **事实**：p110 DIAG 显示 `image1 pd_fifo` 与 `cpu_rx_copy_pd_fifo` 曾有非空条目（`p110-a-m3-full.txt` DIAG 段，如 `cpu_rx_copy_pd_fifo nonempty=2/4`、`image1_pd_fifo nonempty=2/4`），同时 `dis cong ... sbpm=0`，`bbh_rx ... sbpmen=1 sbpm_bb=48 disp_bb=18`。这说明 p110 在 DIAG 点上至少 BBH_RX→dispatcher 的 SBPM 配置已生效，SBPM 本身没有显示拥塞标志。
- **推断**：完整链路为 BBH_RX 收包 → SBPM 分配 BN（`sbpm_bb_id=48`）→ dispatcher（VIQ28 / credit）→ QM q267/q268/group8 → image1 runner t13/t14（PD FIFO 0x1480 / update FIFO 0x16c0）→ CPU_RX_COPY。SBPM 位于该链路最上游；但 p112 SBPM 健康、p110 `sbpmen=1` 且无 SBPM 拥塞，因此**现有证据不把 CPU_RX_COPY 停滞归因于 SBPM 主机初始化缺失**。更值得优先怀疑的是 host 侧其它差异与 `0x8268000c` 别名写风险。

## 7. 优先级排序的验证/最小修复步骤

以下仅为离线建议；本次任务未操作板卡、未改源码/ko。

### P0（先做，读为主）：确认 `0x8268000c` 是否别名并停止潜在数据写
1. **方法**：在 probe（p111 类）运行前/后，用只读 `peek` 分别抓 `0x82600000 words=8`、`0x82680000 words=8`、`0x8268000c`（也可直接看 probe 的 `readl` 前后值）；若两基址返回相同字（像 p112 一样），说明 CPU 窗口回卷/别名。
2. **最小验证/修复实验**：临时禁用 probe 的 `psram @0x8268000c` RMW（不改其它块门控），或改为在确认有独立译码/驱动 API 后再写；重新跑 CPU_RX_COPY 测试，比较 trace 0xC00–0xDFF、image1 PD FIFO、q267/q268、group8 与 CPU 收包计数。
3. **验收**：若禁用后 CPU_RX_COPY 行为变化，说明 `0x8268000c` 写确实影响数据路径（优先修）；若读回仍与 `0x82600000` 一致，则应记录 PSRAM 门控无法通过该物理地址验证，改用 `drv_psram_config_clock_autogate`/BDMF CLI 读回。

### P1：probe 运行态 SBPM 快照（补足 p112 只有 stock、无 p111 的缺口）
1. 在 probe boot 的 `data_path_init` 前后、以及发送流量/停滞时，只读 dump `0x82d2c000` 至少覆盖 `0x000`、`0x02c`、`0x04c`、`0x050`、`0x054`、`0x078`、`0x07c`、`0x098`、`0x09c`、`0x100`、`0x104`、`0x108`、`0x11c`、`0x17c`、`0x180`、`0x184`、`0x188`、`0x18c`、`0x190`、`0x194`、`0x198`、`0x1ac`。
2. 与 §3 的 p112 表逐项对比；重点判据：`INIT_FREE_LIST RDY=1/BSY=0`、`UG_STATUS=0x3`、NACK_MASK=0、`GL_BAC/UGx_BAC` 未越过阈值、`UG_BAC_MAX` 未逼近阈值。若 probe 与 p112 一致，直接排除 SBPM 初始化；若 `RDY=0`，检查 probe 的 `sbpm_init` 是否被跳过/失败（p110 已 rc=0，需看新日志）；若 NACK/EXCL 置位或 BAC 增长到阈值，转查 UG 映射/阈值与释放路径。
3. **最小修复方向**：若发现 probe 阈值/映射与 p112 有差，优先按 stock `sbpm_init`/CFE 值对齐（先只读验证再改）；若 `UG_MAP_HIGH bit19`（SP51）导致 SP51 流量被错误计到 UG0，可评估将 `UG_MAP_HIGH` 设回默认 `0xffffd555`，但必须同时核对 SP51 在 `SP_BBH_HIGH` 中的归属和其他 UG 映射，作为 P2 而非首选。

### P2：回溯 stock/CFE 对 SBPM/PSRAM 的预初始化与时钟同步
1. stock `board-p112stock2.log:453-463` 显示 CFE 在 Linux 前已执行 `XRDP INIT start`、`FPM Address 3e000000`、`data_path_init_basic: Restore HW configuration done. rc=0`、`XRDP INIT Done`；Linux stock probe 仅打印 `_data_path_init` 阶段。probe 与 stock 的差异可能来自 CFE 预初始化状态（如 `UG_MAP_HIGH=0xfff7d555`、`PSRAM` 状态），而不是 Linux 主机代码差异。
2. 若需要在未运行 Linux stock 前对比，可考虑只读读取 `p112` 之外的一次 probe boot SBPM/PSRAM dump（即 P1 的 p111 类采集），或在 stock 上通过 `bdmf` 查询 SBPM/PSRAM 门控当前值，确认 `system_attr_clock_gate_write` 是否实际生效。
3. 不建议在未证明 SBPM 是瓶颈前修改 SBPM 阈值或增加 host 命令写入；p112 的 128 已分配 BN/4095 全局阈值显示余量很大。

## 8. 明确区分的猜测与未决问题

- **猜测**：SBPM 的 BN 最终指向 PSRAM 内的包缓冲；SBPM 是“PSRAM 包缓冲池”的前端管理器。源码只证明它管理 BN 编号和空闲链表，未看到 BN→PSRAM 地址映射；需要驱动/固件源码或实验才能确认。
- **猜测**：`0x8268000c` 写入会落入 PSRAM 数据 offset 0xc；这是基于 p112 两个物理窗口返回值相同的**最可能解释**，不是已证明的硬件行为。
- **未决**：p112 `UG_MAP_HIGH=0xfff7d555` 与默认常量 `0xffffd555` 的 SP51(bit19) 差异是 CFE 有意配置还是配置漂移？当前没有 CFE 源码/文档可确认；`UG_STATUS ACK=3` 且无 NACK 说明目前未导致异常。
- **未决**：stock 的 `system_attr_clock_gate_write` 在 p112 启动时是否实际执行以及写入何处；p112 raw peek 与读回值不一致，需驱动 API/符号级跟踪验证。
- **未决**：probe 运行态 SBPM 寄存器值（无 p111 dump）；目前只能由 p110 的 `sbpm_init rc=0`、`rdp_block_enable rc=0` 和源码一致性推断其初始化通过，不能断言其运行态 BAC/UG_STATUS 与 p112 完全一致。
- **限制**：CPU_RX_COPY runner 微码无 C 源码，只有固件镜像；t13/t14 内部如何/何时调用 SBPM 的 GET_NEXT/BN_CONNECT/FREE 无法从主机源码逐指令证明。
