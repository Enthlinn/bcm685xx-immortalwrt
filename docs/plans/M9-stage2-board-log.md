# M9 Stage 2 上板取证日志（BGW320-505 / BCM96858 / ImmortalWrt 6.18）

> 日期：2026-12-28。实现子代理：s2-impl。
> 代码树：`work/m9-build/owrt-crysister/target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/`
> （未 commit；只改 `bcm6858_xrdp_main.c`，新增 `bcm6858_rnr_probe_fw.h`，微码源码 `docs/plans/M9-stage2-rnr-probe.S`）。
> 设备：BGW320-505，串口日志在 `port/owrt-test/logs/board-<TAG>.log`，每轮测完均已 `hap.py off`。

## 0. 代码改动摘要（m9f/m9j）

- 修正 Stage 1 遗留的 3 个错误偏移（导致 m9e 快照里 SBPM/ITR 读到 `deadbeef`/假值）：
  `XRDP_OFF_ITR=0xd2a08c`、`XRDP_OFF_SBPM_REGS=0xd2c000`、`XRDP_OFF_UBUS_SLV=0xd2a000`。
- 新增 `module_param(stage2, int, 0444)`：
  - `stage2=0`（默认）：只跑 Stage 1.5 只读扩展（BPCM dump、16 核 RNR、BBH decode、FPM/SBPM/QM/UBUS/时钟门控读）。
  - `stage2=1`：在只读扩展之后执行 S2-1/S2-2（BPCM 上电确认+写路径测试、时钟门控 bypass、停 Core0、清 MEM/CNTXT、载 8192 word NOP、启 Core0、观察后停回）。
  - `stage2=2`：在 `stage2=1` 基础上再执行 S2-3（载 26-word 探针微码，写 RNR_MEM 标志并触发 `UBUS_SLV.ITR` bit0，宿主机读回验证）。
  这样同一内核镜像只需改 DTB `/chosen/bootargs` 追加 `bcm6858_xrdp.stage2=N` 即可切换风险级别，不必反复重编译。
- `stage2` 通过 `/chosen/bootargs` 传递（模块参数），DTB 由 `dtc` 从构建产物 DTB 反编译、追加 bootargs 后重编：
  - `k618m9f.dtb`：原 bootargs（stage2=0）
  - `k618m9g.dtb`：追加 `bcm6858_xrdp.stage2=1`（m9g 启动使用）
  - `k618m9i.dtb`：追加 `bcm6858_xrdp.stage2=2`（m9i 使用）
  - `k618m9j.dtb`：与 `k618m9i.dtb` 相同（`stage2=2`，8275 B；m9j 使用）
- m9h 修复：`bcm6858_bpcm_dump()` / `bcm6858_stage2()` 的 zone 数 clamp 由 `cap&0xff > 16 → 16` 改为与 P3 一致的 `cap&0xff 不在 1..16 → 1`。
  原因：m9f 实测 QM(0x10d) caps 读回 `0x08c70f60`（低 8 位 \(0x60=96\)），按旧 clamp 会去读写 QM zone1..15（读回全 0，不是有效 zone），有误写风险；
  P3 语义（`port/xrdp/xrdp_m3_probe_main.c:1350-1351`）为越界当 1 个 zone。改后 QM 只操作 zone0（实测已 ON）。
- `stage2=2` 微码：`docs/plans/M9-stage2-rnr-probe.S`，用 `vendor/.../bcm6856-rnr-offload/runner/rnr-asm.py` 汇编（GEN4 v41），
  生成 `bcm6858_rnr_probe_fw.h`（128 words 数组，前 26 word 有效，其余 NOP `0xFC000000`）。微码（26 word 实际编码）：
  - word0 `jmp 6`（`06800006`），word3 `jmp 3`（`06800003`，trap 自旋）；
  - word6 `movi.hi.z r12,0x5a5a`，word7 `movi.lo r12,0x1234`，word8 `st.w r12,[0x0100]`，word9–13 写 `MEM[0x104]=0xbeef`、`MEM[0x108]=1`、`st.d r8,[0x010c]`、`movi.hi.z r12,0x82d2`、`movi.lo r12,0xa08c`，word14 `movi r8,0x10`，word15 `dma_wr.imm r8,r12,mode=1,len=4,flags=0`，word16–17 `nop`，word23 `jmp 23`（自旋）。
  - 预期：PC_STS 停在 word 23（`0x17`，或字节地址 `0x5c` 附近），MEM[0x100]=0x5a5a1234、[0x104]=0x0000beef、[0x108]=1，`UBUS_SLV.ISR` bit0 置位。
- m9j 新增 S2-4（`stage2=2` 内，接在 S2-3 之后）：Runner 唤醒实验。依据 6856 host-bridge 微码契约，把 `RNR_CNTXT[0/1].r16`（偏移 `thread*0x80+0x20`）写成 `(bytePC<<16)` = `0x00180000`（word 6），先置 EN=1，再分别向 `RNR_REGS.CFG_CPU_WAKEUP (+0x04)` 写线程号 `1`、`0`，每次等 0/1ms/10ms/50ms 观察 `PC_STS/PROF/WAKE/MEM[0x100]`，若 `MEM[0x100]==0x5a5a1234` 则打印 SUCCESS。

## 1. m9f — Stage 1.5 只读扩展（`stage2=0`）

- 构建：`build-m9f.log`，`BUILD_RC=0`（11:11 完成，~6.5 min）。
- 镜像：`work/m9-build/k618m9f.elf`（payload md5 `df686c02e6b8c195e07e7a8bf3cafacf`，DTB 8255 B，与 DTS 一致）。
- 上板：`p125_boot.py`，串口日志 `port/owrt-test/logs/board-m9f.log`；内核 2.1s 进入 `/init`，未出现 WARNING/Oops；探针输出在 1.86–2.04s。测后 `hap.py off -> OK`。
- 关键行（节选，均为 `bcm6858_xrdp 82000000.ethernet:`）：

### 1.1 BPCM / PMB 实读（6.18 内核直接 MMIO 访问成功）

PROCMON=`0x80280000`，PMBM[bus1] = PROCMON + `0xc0 + 1*0x20`；CTRL/WR/RD = +0x00/+0x04/+0x0c；实测命令格式与 P3/`port/support/bcm_pmc.c` 一致。

```
BPCM XRDP dev=0x10c caps=0x00000b03 nz=3 sr=0xffffffff zones: z0=0x2c001000[ON] z1=0x2c001000[ON] z2=0x2c001000[ON]
BPCM XRDP_QM dev=0x10d caps=0x08c70f60 nz=16 sr=0x000000ff zones: z0=0x2c001000[ON] z1..z15=0x00000000[off]
BPCM RC_QUAD0 dev=0x10e caps=0x00000201 nz=1 sr=0xffffffff zones: z0=0x2c001000[ON]
BPCM RC_QUAD1 dev=0x10f caps=0x00000201 nz=1 sr=0xffffffff zones: z0=0x2c001000[ON]
BPCM RC_QUAD2 dev=0x110 caps=0x00000201 nz=1 sr=0xffffffff zones: z0=0x2c001000[ON]
BPCM RC_QUAD3 dev=0x111 caps=0x00000201 nz=1 sr=0xffffffff zones: z0=0x2c001000[ON]
```

- 与 M8 实测一致：XRDP caps `0xb03`(3 zones)、RC_QUAD caps `0x201`(1 zone)、SR 值 `0xffffffff` / QM `0x80`→实读 `0xff`，zone0 `0x2c001000`(PWR_ON_STATE=bit26 置位)。
- 异常点：QM caps 读回 `0x08c70f60`（低 8 位 0x60），与 M8 p101 日志 `0x201` 不同；SR/zone0 正常。
  m9f 的 Stage1.5 dump 因此打印了 16 个 zone（zone1..15 读 0，无写）。已按 P3 语义改为 `nz=1`（m9h 生效）。
- 结论：CFE/stock 已给 XRDP(3 zones)/QM(z0)/RC_QUAD0..3(z0) 上电；Stage 2 可直接做 PMB 写路径测试和寄存器访问。

### 1.2 RNR 16 核只读快照（公式验证成立）

公式：`REGS=0x82280000+quad*0x100000+core*0x1000`，`MEM/INST/CNTXT=0x82200000+quad*0x100000+core*0x20000(+0/+0x10000/+0x18000)`，
全部落在 xrdp 窗口 `0x82000000..0x82e51000` 内；Phase A 先读 4 个 quad core0，全部未触发 fault/异常值（非 0xffffffff/0xdeadbeef），Phase B 全扫 16 核。

| quad/core | GLOBAL_CTRL | EN | CPU_WAKEUP | INT_CTRL | INT_MASK | GEN_CFG | PC_STS | PC[12:0] | PC_RET | PROFILING_STS | IDLE | THR | ACT |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| q0c0 | 0x01ffe701 | 1 | 0 | 0 | 0 | 0 | 0x00000f32 | 0xf32 | 0x0 | 0x00016000 | 1 | 5 | 0 |
| q0c1 | 0x01ffe701 | 1 | 0 | 0 | 0 | 0 | 0x015203be | 0x3be | 0x152 | 0x00006000 | 1 | 1 | 0 |
| q0c2 | 0x01ffe701 | 1 | 3 | 0 | 0 | 0 | 0x0000027a | 0x27a | 0x0 | 0x0000e000 | 1 | 3 | 0 |
| q0c3 | 0x01fd5e00 | 0 | 0 | 0 | 0 | 0 | 0x00000001 | 0x1 | 0x0 | 0x00000000 | 0 | 0 | 0 |
| q1c0..q3c3 (12核) | 0x01fd5e00 | 0 | 0 | 0 | 0 | 0 | 0x00000001 | 0x1 | 0x0 | 0x00000000 | 0 | 0 | 0 |

- 16 核表：q0 的 core0/1/2 为 stock 启用态（GCTRL `0x01ffe701` = `(0x7f<<18)|(999<<8)|EN`；MICRO_SEC_VAL=999），其余 13 核 EN=0、GCTRL `0x01fd5e00`（MICRO_SEC_VAL=94？`(0x1fd5e00>>8)&0x3ff=0x5e`，EN=0）。
- 与设计预期差异：M7/M3 曾看到 `rnr[0..4] gctl=0x01ffe701`；本机 6.18 只读实测仅 q0 c0..c2 为 `0x01ffe701`，其余为 `0x01fd5e00`（可能 CFE/stock 只初始化了前 3 核）。**Stage2 只操作 q0c0（0x82280000）**，不碰其他核。
- PROFILING_STS 判读：3 个 EN=1 核均 `IDLE_NO_ACTIVE_TASK=bit13=1`、`CURR_THREAD_NUM=5/1/3`、`PROFILING_ACTIVE=0` → 当前无活动 task（线程在等待/定时）。
- PC_STS 观察：同一快照节（更早 1.8s）中 q0c0 的 `RNR_REGS+0x5c=0x00000496`，Stage1.5 复读为 `0x00000f32`；结合研究笔记 §2.3（IDLE=1 时低 13 位为自由计数/噪声），**PC 低 13 位不能单独用来判活**，需配合 PROFILING_STS.IDLE 与（自写微码时）MEM 标志。
- RNR_REGS 其他实读（q0c0）：`+0x14=0x000002a1`、`+0x20=0x00000012`、`+0x24=0x8000002e`、`+0x28=0x0004001d`、`+0x2c=0x000008ff`、
  `+0x40(DDR_CFG)=0x002000f0`、`+0x44(PSRAM_CFG)=0x00000826`、`+0x4c=0x00000001`、`+0x60..+0xcc` 多为 `0x00badadd`。
- CNTXT 读（EN=1 时）：t0..t3 各 `042c101e b4020818 30000020 042c101e` 重复 pattern（EN=1 下不是真实内容，符合设计说明）。
- UBUS_SLV：`ISR(+0x80)=0x00000000 ISM=0x00000000 IER=0x00000000 ITR=0x00000000`（stock 未触发中断）。

### 1.3 BBH_TX 实读与解码

原始（+0x000..0x060）：
```
0x000: 00000000 17301614 00000000 20200001 00000545 00000000 000803ac 00000000
0x020: 00100400 00100400 00000c02 0f000000 00000000 00000000 00000000 1805fcbf
0x040..0x060: 全 0
0x400: 00090000 deadbeef ×7     // 0x420..0x440 全 deadbeef, 0x450=00080008
0x500: 00000000 deadbeef ×3
0x600: 00000000 00000001 009f015f 00000001 00000001 deadbeef deadbeef
0x078: 00000000 (BBH_TX_GATE)
0x0b8: 0f200f01 (BBH_TX clkgate)
```
解码：
- `MACTYPE=0x0`；`BBCFG_1=0x17301614`：DMASRC=20、SDMASRC=22、SBPMSRC=48；`BBCFG_2 @0x08=0`：PDRNR0SRC=0、PDRNR1SRC=0、STSRNRSRC=0。
- `DDRCFG @0x0c=0x20200001`：BUFSIZE=1、BYTERESULT=0、DDRTXOFFSET=0x0、HNSIZE0=32。
- `RNRCFG_1 @0x10=0x00000545`：TCONTADDR=0x545、SKBADDR=0x0；`RNRCFG_2 @0x18=0x000803ac`：PTRADDR=0x3ac、TASK=8。
- `DMACFG @0x20=0x00100400`：DESCBASE=0x0、DESCSIZE=16、MAXREQ=16；`SDMACFG @0x24=0x00100400`；`SBPMCFG @0x28=0x00000c02`；
  `DDRTMBASEL @0x2c=0x0f000000`、`DDRTMBASEH @0x34=0`。
- `DFIFOCTRL @0x3c=0x1805fcbf`：PSRAMSIZE=0xbf、DDRSIZE=0x17f、PSRAMBASE=0x180。
- `BBROUTE @0x44=0x00000000`：ROUTE=0、DEST=0、**EN=0**（stub 未启用）；`Q2RNR @0x48=0`：Q0=0、Q1=0。
- LAN 配置：`PDBASE @0x400=0x00090000`（FIFOBASE0=0、FIFOBASE1=9）；`PDSIZE @0x450=0x00080008`（FIFOSIZE0=8、FIFOSIZE1=8）；
  `PDWKUPH @0x500=0`；`PD_BYTE_TH @0x550=0`；`PD_BYTE_TH_EN @0x600=0`；`PDEMPTY @0x604=1`；
  `TXTHRESH @0x608=0x009f015f`；`EEE @0x60c=1`；`TS @0x610=1`。
  PDBASE/PDSIZE 与调研笔记 §3.1 的 stock 6858 值（base0=0/base1=9，size0=size1=8）**完全一致**，证实它们是 PD FIFO 槽位索引而非 DDR 地址。
- DBG（+0x700..0x728）：SRAMPD/DDRPD/PDDROP/STSCNT/STSDROP/MSGCNT/MSGDROP/GETNEXTNULL/FLUSHPKTS/LENERR 全 0。
- 0x400 区大量 `deadbeef`：该 LAN 实例未使用的寄存器读回总线默认值，属正常。

### 1.4 BBH_RX 实读与解码

原始（+0x000..0x078）：
```
0x000: 00301216 00000004 00000000 00000000 00000000 00000000 00000000 00000000
0x020: 00000808 40404040 05ee05ee 05ee05ee 00000012 00000000 00000000 00000003
0x040: 00000000 000000ff 00000000 deadbeef 00000000 00000000 00000000 00000000
0x060: 00000000
0x064: 0000000f 00000000 00000000 00000000 00000000 0f200f01
```
解码：
- `BBCFG @0x00=0x00301216`：SDMABBID=22、DISPBBID=18、SBPMBBID=48；`DISPVIQ @0x04=4`：NORMALVIQ=4、EXCLVIQ=0。
- `MINPKT0 @0x24=0x40404040`、`MAXPKT0 @0x28=0x05ee05ee`、`MAXPKT1 @0x2c=0x05ee05ee`、`SOPOFFSET @0x30=0x12`。
- `FLOWCTRL @0x34=0`、`CRCOMITDIS @0x38=0`；`ENABLE @0x3c=0x3`：**PKTEN=1、SBPMEN=1**（stock 已开启 BBH_RX 收包/写 SBPM）。
- `G9991EN @0x40=0`、`PERFLOWTH @0x44=0xff`、`PERFLOWSETS @0x48=0`；`MINSEL0/MAXSEL0/MINSEL1/MAXSEL1 @0x50..0x5c=0`。
- `MACMODE @0x60=0`、`SBPMCFG @0x64=0x0f`、`RXRSTRST @0x68=0`、`RXDBGSEL @0x6c=0`、`RADDR_DECODER @0x70=0`、`NONETH @0x74=0`；`+0x78=0x0f200f01`（clkgate）。

### 1.5 FPM / SBPM / QM / 时钟门控 / UBUS 实读

```
Stage1.5 SBPM INIT_FREE_LIST=0x81ffc000 base=0x0 offset=0x7ff BSY=0 RDY=1
Stage1.5 FPM_CTL=0x00010000 POOL1_EN=1 INIT_MEM=0 INTR_MSK=0x00007fff INTR_STS=0x00000001 STAT2=0x1800f2a8 tokens=62120
Stage1.5 FPM POOL1_CFG1=0x01000000 bufsize=1 CFG2=0x00000000 CFG3=0x00000000 XON_XOFF=0x10001040
Stage1.5 QM ENABLE_CTRL=0x00000307 FPM_CONTROL=0x00100100 FPM_BASE_ADDR=0x000f0000 PDFIFO_PTR256=0x00000909
Stage1.5 CLKGATE BBH_RX+0x78=0x0f200f01 bypass=1 timer=0x0f keepalive=0
Stage1.5 CLKGATE BBH_TX+0xb8=0x0f200f01 bypass=1 timer=0x0f keepalive=0
Stage1.5 CLKGATE QM+0x500=0x0f200f01 bypass=1 timer=0x0f keepalive=0
Stage1.5 CLKGATE DSPTCHR+0x0c=0x0f201401 bypass=1 timer=0x14 keepalive=0
Stage1.5 CLKGATE PSRAM+0x8000c=0x00000000 (read-only; bypass=0 timer=0x00 keepalive=0)
Stage1.5 RNR_QUAD0+0x570=0x00000f20 time=0x20 powersave=0xf | +0x574=0x00000007 +0x800=0x00000000
Stage1.5 RNR_QUAD1..3+0x570=0x00000000 | +0x574=0x00000000 | +0x800=0x00000000
```
- SBPM：`RDY=1`（bit31）、`BSY=0`（bit30）、`INIT_OFFSET=0x7ff`（2048 tokens；design 猜测 stock 0xfff，实测为 0x7ff）、`INIT_BASE_ADDR=0`。
  SBPM+0x000 区其余：`+0x04=0x000fc000`、`+0x0c=0x810fc000`、`+0x14=0x00400000`、`+0x1c=0x00004000`、`+0x28=0x00004000`、`+0x2c=0x0f200f01`、`+0x38=0x800fc000`。
- FPM：`CTL=0x00010000` → `POOL1_EN=bit16=1`；`STAT2=0x1800f2a8`，低 17 位 tokens=`0x0f2a8=62120`（非 0，池已初始化）；`INTR_MSK=0x7fff`、`INTR_STS=1`。
- QM：`ENABLE_CTRL=0x00000307`；`FPM_CONTROL=0x00100100`；`FPM_BASE_ADDR=0x000f0000`（注意：不是设计猜测的 0x1e000000；0xf0000 对应 FPM 窗口 0x82a00000 的相对页/字偏移，待与 FPM 物理基址核对）；`PDFIFO_PTR256 @0x6400=0x00000909`。
- 时钟门控：BBH_RX/TX、QM、DSPTCHR 均已是 bypass=1 + timer；只有 RNR_QUAD0+0x570=`0x00000f20`（timer=0x20, powersave=0xf）非 stock bypass，quad1..3 为 0。
  PSRAM+0x8000c 读回 0，而且该处疑似数据别名区（M8 曾读回 IPv6 样式数据 0x353a3061），Stage 2 不写它，只记录。
- UBUS_SLV：ISR/ISM/IER/ITR 全 0（m9e 中 ITR 的假值来自旧偏移 0x12a08c，已修正为 0xd2a08c）。

### 1.6 m9f 结论

1. 6.18 内核可直接 MMIO 访问 BPCM/PMB（`0x80280000 + 0xc0`），读路径实测正常，结果与 M8 的 P3 日志一致。
2. RNR 16 核公式成立，未触发 fault；stock 只启用了 quad0 的 core0/1/2（`GCTRL=0x01ffe701`，其余 `GCTRL=0x01fd5e00` EN=0）。
3. BBH_TX LAN `PDBASE=0x00090000`/`PDSIZE=0x00080008` 与调研一致；`BBROUTE.EN=0`；BBH_RX `ENABLE=0x3`（PKTEN+SBPMEN）已是 stock 值。
4. SBPM RDY=1、FPM POOL1_EN=1 且 tokens=62120、QM ENABLE_CTRL=0x307，底层 fabric 已由 CFE/stock 初始化。
5. 发现并修复 QM caps 异常导致的 nz=16 误判（m9h 生效）。

## 2. m9h — Stage 2 Core0 NOP 测试（`stage2=1`）

- TAG/镜像：内核为 m9h 构建产物（`k618m9h.elf`，payload md5 `3bf60c5297fb9fc5f8ad1e01864e8362`）；**首次 m9h 启动误配了原 DTB（stage2=0）**，只重复了一遍 Stage1.5；随后以 `TAG=m9g`（同 ELF）+ `k618m9g.dtb`（bootargs 追加 `bcm6858_xrdp.stage2=1`，8275 B）启动成功。日志 `port/owrt-test/logs/board-m9g.log`（boot 到 /init，无 Oops/panic）。测后 HA off OK。
- BPCM（6.18 内核直接 MMIO 读写成功）：
  - XRDP `0x10c` z0..z2、XRDP_QM `0x10d` z0、RC_QUAD0..3 `0x10e..0x111` z0 全为 `0x2c001000`（`PWR_ON_STATE=1`），零写。
  - 同值写回测试：`dev=0x10c SR_CONTROL sr=0x08d20f7b rb=0x08d20f7b rc=0`（写读回一致）。
- 时钟门控（写入均读回一致，结束时全部恢复）：

| 位置 | old | new | rb |
|---|---|---|---|
| BBH_TX+0xb8 | 0x0f200f01 | 0x0f20c801 | 0x0f20c801 |
| BBH_RX+0x78 | 0x0f200f01 | 0x0f20c801 | 0x0f20c801 |
| QM+0x500 | 0x0f200f01 | 0x0f20c801 | 0x0f20c801 |
| DSPTCHR+0x0c | 0x0f201401 | 0x0f20c801 | 0x0f20c801 |

  RNR_QUAD 的 `+0x570/0x574` 实为 `POWERSAVE_CONFIG/POWERSAVE_STATUS`（q0: cfg=0xf20→0xc8 读回 0xc8，status=0x7；q1..3: cfg 0→0xc8，status=0），已恢复。
- Core0 停机（写 `GLOBAL_CTRL &= ~1` 生效）：
  - before `GLOBAL_CTRL=0x01ffe701`（EN=1，MICRO_SEC_VAL=0x3e7）；after `0x01ffe700`（EN=0），`PC_STS=0x00000e9b`，`PROF=0x00016000`（IDLE=1），立即 idle。
  - **halt 后首次读到真实 RAM 内容**：`MEM[0x0..0x1c]` 全 0；`INST[0..7] = 06800006 fc000000 fc000000 06800023 fc000000 fc000000 3212a642 3222a683`；`INST[0x7fe0..]` 全 `fc000000`；`CNTXT t0/t13/t14` 全 0。→ stock 固件入口：word0 `jmp 6`（`06800006`）、word3 `jmp 0x23`（`06800023`，trap）、word6 `ld.w r1,[0x64]`、word7 `ld.w r2,[0x68]`（`0x3212a642`/`0x3222a683` → word6 指向 MEM+0x64、word7 指向 +0x68，与 6856 host-bridge 的 boot_init 载全局寄存器布局一致）。**注：EN=1 时同地址读回的是伪 pattern（如 CNTXT 全 0x042c101e b4020818 30000020…），只有 EN=0 后才是真实值。**
- NOP 固件装载：`INST[0]=INST[8191]=0xfc000000` 读回正确；`GLOBAL_CTRL 0x01ffe700 -> 0x01ffe701` 读回 EN=1。
- 运行观测（EN=1 时 `PC_STS` 低 13 位在 0x7a2..0x1b4a 间变化 → 像自由运行计数器，不是单调 PC；`PROF` 始终 `0x00016000`，IDLE=1、THR=5、ACT=0）：

| t | PC_STS | PROF |
|---|---|---|
| +0us | 0x00000ab6 | 0x00016000 |
| +1000us | 0x00000cc6 | 0x00016000 |
| +10000us | 0x000007a2 | 0x00016000 |
| +50000us | 0x00001b4a | 0x00016000 |

- 结束：`HALT(end) GLOBAL_CTRL=0x01ffe700 EN=0`，CLKGATE restore[0..7] 全部读回原值，`Stage2 end`。
- 结论：S2-1/S2-2/S2-3 的 BPCM 上电查询、时钟门控、停核、载 NOP、置 EN 全部按设计读到预期值；但仅置 `GLOBAL_CTRL.EN=1` 观察不到 Core0 在执行（PC_STS 呈自由计数、PROF 永不 ACT），需要 S2-3 微码探针进一步区分"未取指"还是"取了 NOP"。

## 3. m9i — S2-3 探针微码（`stage2=2`）

- TAG/镜像：`TAG=m9i`，`k618m9i.elf`（同 m9h ELF）+ `k618m9i.dtb`（`stage2=2`，8275 B）。日志 `port/owrt-test/logs/board-m9i.log`，启动成功（/init 行 846，无 Oops/panic）。
- 源码 `docs/plans/M9-stage2-rnr-probe.S` → 26 word（`bcm6858_rnr_probe_fw.h`）：word0 `jmp 6`；word3 `jmp 3`（trap 自旋）；word6 `movi.hi.z r12,0x5a5a`、word7 `movi.lo r12,0x1234`、word8 `st.w r12,[0x0100]`、word9–13 写 `MEM[0x104]=0xbeef`、`MEM[0x108]=1`、`st.d r8,[0x010c]`、`movi.hi.z r12,0x82d2`、`movi.lo r12,0xa08c`、`movi r8,0x10`、`dma_wr.imm r8,r12,mode=1,len=4,flags=0`、`nop nop`，word23 `jmp 23`（自旋）。
- 现场行：
  - `S2-3 HALT(before load) GLOBAL_CTRL=0x01ffe700 EN=0`
  - `S2-3 load: INST[0]=0x06800006 INST[6]=0xb0c5a5ac INST[23]=0x06800017 (expect 06800006/b0c5a5ac/06800017)`
  - `S2-3 enabling Core0 GLOBAL_CTRL 0x01ffe700 -> 0x01ffe701`（EN=1）
  - RUN 观测：+0us `PC_STS=0x760`，+1ms `0x6f4`，+10ms `0x1ac8`，+50ms `0x1488`；`PROF=0x00016000`（IDLE=1 THR=5 ACT=0）恒定。
  - `S2-3 HALT(end) GLOBAL_CTRL=0x01ffe700 EN=0 PC_STS=0x00000a6b PROF=0x00016000`
  - `S2-3 MEM[0x100..0x11c]` 全 0；Stage1.5 的 UBUS_SLV ISR/ISM/IER/ITR 全 0（预期的 DMA 写 `0x82d2a08c` 也没发生）。
- 结论（重要）：
  1. 6858 RNR ISA 与 6856 相同（GEN4 v41），自写探针编码经 `rnr-asm.py` 校验、与 6856 已跑通微码同族，装载读回正确；ISA/编码不是失败原因。
  2. **仅 `GLOBAL_CTRL.EN=0→1` 不会复位/重启 Runner 核心**：EN=0 后 `CNTXT` 真实值为全 0，而 EN=1 时 `THR=5`、`PC_STS` 自由计数，说明核心保持 stock 的休眠/状态；核心没有从 word 0 取指，探针未执行。这与 6856 驱动"halt 后载入即跑"的假设在 6858 上不成立（或需要额外唤醒步骤）。
  3. 失败原因定位在"CPU 启动/唤醒机制"而非固件装载或 EN 位；`CFG_CPU_WAKEUP` 字段与 6856 host-bridge 线程上下文约定（`RNR_CNTXT[thread].r16=(bytePC<<16)|low16`，写 `CFG_CPU_WAKEUP` 线程号触发）成为下一步 S2-4 实验。

## 4. m9j — S2-4 Runner 唤醒实验（`stage2=2`）

- TAG/镜像：`TAG=m9j`，`k618m9j.elf`（payload md5 `4bd83e5a4705b3c4150cd01a653ed36f`，大小 27934728 B，内核 `linux-6.18.64` 构建 rc=0，11:45 完成，~5.5 min）+ `k618m9j.dtb`（`stage2=2`，md5 `0efcf5edff117757912f872123f3aa83`，8275 B）。已 scp 到路由器 `/tmp/tftp` 并核对 md5 一致。日志 `port/owrt-test/logs/board-m9j.log`（66175 B；3.02s 到 `Run /init`，无 Oops/panic；p125_boot 打印 `booted False panic False` 只因脚本的 booted 匹配串未命中，实际已正常启动，`PHY2 link watcher` 在 2.96s 启动、link=1000/full）。**测后 `hap.py off -> OK`，192.168.1.254 关闭（ping FAIL）**。
- 做法：在 S2-3 结束后重新载入探针微码，把 `RNR_CNTXT[0].r16` 和 `RNR_CNTXT[1].r16`（偏移 `0 + 0x20` 与 `0x80 + 0x20`，BE32）都设为 `0x00180000`（= byte PC 0x18 = 指令 word 6 → `boot_main`），先置 `GLOBAL_CTRL` EN=1，再依次向 `RNR_REGS.CFG_CPU_WAKEUP (+0x04)` 写线程号 `1`、`0`，每轮等 0/1ms/10ms/50ms 观察。
- 关键实读行（`bcm6858_xrdp 82000000.ethernet:`）：
  - `S2-4 CNTXT[0].r16=0x00180000 CNTXT[1].r16=0x00180000`（写读回一致）
  - `S2-4 enable Core0 GLOBAL_CTRL 0x01ffe700 -> 0x01ffe701`
  - `S2-4 try wake thread1: WAKE(before)=0x00000000 INTC=0x00000000 INTM=0x00000000 GEN=0x00000000`
  - `S2-4 wake thread1 wrote 0x1 -> WAKE=0x00000001`
  - `+0us WAKE=0x1 PC_STS=0x00000019 PC=0x19 PROF=0x00004000 IDLE=0 THR=1 ACT=0 MEM[0x100]=0x5a5a1234`
  - `+1000us PC_STS=0x19 PROF=0x4000 IDLE=0 THR=1 MEM[0x100]=0x5a5a1234`
  - `+10000us PC_STS=0x18 PROF=0x4000 IDLE=0 THR=1 MEM[0x100]=0x5a5a1234`
  - `+50000us PC_STS=0x18 PROF=0x4000 IDLE=0 THR=1 MEM[0x100]=0x5a5a1234`
  - `S2-4 SUCCESS: probe executed via wake thread1`
  - `S2-4 MEM[0x100..0x11c]: 5a5a1234 0000beef 00000001 00000000 00000000 00000000 00000000 00000000`
  - `Stage1.5 UBUS_SLV: ISR=0 ISM=0 IER=0 ITR=0`（`dma_wr.imm r8=0x108, r13=0x82d2a08c` 未观察到 ITR 置位，见下）
  - `Stage2 HALT(end) GLOBAL_CTRL=0x01ffe700 EN=0 PC_STS=0x00000017 PROF=0x00004000`
  - CLKGATE restore[0..7] 全部读回原值，`Stage2 end`。
- 判读（**机制已确认**）：
  1. **写 `RNR_REGS.CFG_CPU_WAKEUP.THREAD_NUM=1` 成功调用 Runner 线程 1**：`THR` 从 stock 的 5 变为 1，`IDLE` 从 1 变 0，`PROF` 从 `0x00016000` 变为 `0x00004000`，`PC_STS` 在 0x17/0x18/0x19 间跳（word 23 `jmp 23` 自旋 + 两个 `nop` 延迟槽 0x18/0x19），`MEM[0x100..0x108]` 被探针写成 `5a5a1234/0000beef/00000001` 且 `HALT(end)` 后 `PC_STS=0x17`。**因此 `PC_STS.CURRENT_PC` 是 word 地址（0x17=word 23），而 `CNTXT.r16` 存的是 byte PC（0x18=word 6×4）<<16**。
  2. 仅写 `GLOBAL_CTRL.EN=1` 不会让核心从 word 0 取指（m9i 已证）；**必须**先装线程上下文（`CNTXT[thread].r16` 等，BE32）再写 `CFG_CPU_WAKEUP=thread` 才能唤醒对应线程执行。线程 1（值 1）已成功；无需尝试线程 0（代码里因已是 SUCCESS 直接 break）。
  3. 探针的 `st.w/st.d` 对 `RNR_MEM` 的绝对偏移写入 100% 生效；但随后的 `dma_wr.imm`（src MEM 0x108=1 → dst `0x82d2a08c` UBUS_SLV.ITR）未观察到效果（ITR 读回 0）。可能原因：`dma_wr.imm` 的 mode/flags 或目标地址需用 UBUS 物理基（6856 为 0x82d9808c，6858 的 UBUS_SLV 偏移需再核对，也可能需要先置 IER/ISM 或 64-bit 源对齐），留作 S2-5 验证项。
  4. 收尾状态明确：Core0 `EN=0`、探针固件驻留 INST（如需还原 stock 固件可从 flash 提取或重新上电）、时钟门控已恢复 stock 值；本次运行未启用任何 BBH_RX/TX 或 IRQ，板子已断电。

## 5. 总结与下一步

### 5.1 已确认结论
1. 6.18 内核可直接 MMIO 访问 PMB/BPCM（`procmdev=0x80280000 + 0xc0 + bus*0x20`，`PMB_ADDR_XRDP=0x10c` 等），6.18 无需 6858 SDK 的 read/write BPCM 封装；BPCM 各 zone 已 ON、`SR_CONTROL` 可写可读回；clock gate 写回读一致且可恢复。
2. RNR 16 核公式、BBH_TX/RX、FPM/SBPM/QM、UBUS_SLV 地址/解码均已实测；修正旧 Stage 1 的 3 个错误偏移（`ITR=0xd2a08c`、`SBPM_REGS=0xd2c000`、`UBUS_SLV=0xd2a000`）。
3. **Runner 启动链**：`halt(EN=0) → 载 INST(NOP 或微码，BE32) → 清 MEM/CNTXT → 写 CNTXT[thread].r16=(bytePC<<16)|low16（6858 stride=0x80、r16 在 +0x20、word 3 为 hole）→ 置 EN=1 → 写 CFG_CPU_WAKEUP(+0x04).THREAD_NUM[3:0]=thread` 即可让指定线程执行（m9j thread 1 实测成功）。仅 EN=1 不会复位/启动核心（m9i 证实）。
4. 6858 RNR ISA = GEN4 v41（与 6856 同一 `rnr-asm.py`）；`st.w/st.d` 写 MEM 有效；`dma_wr.imm` 尚未验证成功。

### 5.2 下一步（建议）
- **S2-5**：验证线程/唤醒全套寄存器与 `dma_wr`：① 核对 6858 `UBUS_SLV` 基址（`XRDP+0xd2a000` vs `0x82d98000`）与 ITR 写语义（先置 IER/ISM？）；② 用 wake 后的线程 0 和线程 2+（多线程并发）验证 thread 号映射与 `ctx_sleep` 语义；③ 检查 `CFG_CPU_WAKEUP` 是否需要在每次唤醒前清 0 或写后自动清；④ 验证 GEN_CFG/INT_CTRL/INT_MASK 使能及 GIC SPI 160 中断上报。
- **S2-6**：在 6858 上实现最小 host-bridge 微码（参考 6856 `rnr_host_bridge.S` 的线程 0/1 上下文与 `CFG_CPU_WAKEUP` 协议，适配 6858 的 `RING/CNTXT` 偏移与 `BBH_TX 0x82d00000`/`BBH_RX 0x82d02000`/`SBPM 0x82d2c000` 基址，以及 QM `FPM_BASE_ADDR=0xf0000` 的地址换算）。
- **S2-7**：恢复/固化收尾：目前每次启动只做一次性探针并把 Core0 停在 EN=0 + 探针固件驻留 INST；正式驱动需在 probe 内完整初始化后保持运行，或在不成套时恢复 stock 固件（可从 CFE/stock 镜像提取 6858 stock RNR 固件，或保证每次 probe 重载自己的微码）。
- 文档与镜像：本轮产物留在 `work/m9-build/k618m9j.{elf,dtb}`（未 commit）；`docs/plans/M9-stage2-rnr-probe.S` 可作后续微码基线。

## 6. m9k — S2-5 基线（UBUS 初始化 + 主机 ITR 自测）

- TAG/镜像：`TAG=m9k`，`k618m9k.elf`（md5 `0a6b2e40a452ec4f2444c3ef49e57f74`，27938824 B）+ `k618m9k.dtb`（md5 `0efcf5edff117757912f872123f3aa83`，`stage2=2`）。日志 `port/owrt-test/logs/board-m9k.log`（69636 B，3.1s 到 `Run /init`，无 Oops/panic）。测后 `hap.py off`。
- 改动：驱动新增 S2-5（UBUS_SLV VPB/APB 窗口、UBUS_MSTR0/1 EN/HYST、RQ0..3 token[1]/token[20]/decode win0/win1、RNR_QUAD decode）+ `request_irq`（`platform_get_irq_optional`=15）+ 主机写 ITR 自测；探针仍为 m9j 微码（`dma_wr` 用 r13 奇对写 `0x82d2a08c`）。
- 关键实读（`bcm6858_xrdp 82000000.ethernet:`）：
  - `Stage2 S2-5 UBUS_SLV before: VPB_BASE=0x82d00000 VPB_MASK=0xffe00000 APB_BASE=0x82e00000 APB_MASK=0xffe00000 DQM_BASE=0x00000000 DQM_MASK=0xffffffff`
  - `Stage2 S2-5 UBUS_MSTR0/1: EN=0x00000001 REQ_CNTRL=0x90030000 HYST=0x00020002`
  - `Stage2 S2-5 RQ0..3: tok1=0x4->0x8 (RQ0) / 0x4->0x4 (RQ1..3), tok20=0x1, win0attr 0->0x000a1e02, win1 0->0x001e0000/0x001e0000/0x00021902`
  - `Stage2 S2-5 host ITR=1: ISR=0x00000001 ISM=0x00000001 IER=0x00000001 ITR=0x00000000 irq_count=0`（写 ITR 自清、ISR bit0 置位；但 IRQ handler 未计数）
  - `Stage2 S2-5 after probe dma_wr ITR: ISR=0x00000000 IER=0x00000001 ITR=0x00000000 irq_count=0`
  - `Stage2 S2-6a PASS: magic=5a5a1234/0000beef sum=6688aacc xor=444444cc W0=048d0000 W1=00000100 W2=84000000 W3=00000000 done=11112222`
- 结论：主机侧 UBUS 寄存器可写、ISR 可由 host 写 ITR 置位（GIC 路由问题在 m9l 修）；探针 `dma_wr` 仍不生效；S2-6a 纯共享内存闭环首次 PASS。

## 7. m9l — UBUS 解码窗 / GIC 修正 + S2-6a 闭环（16B 描述符）

- TAG/镜像：`TAG=m9l`，`k618m9l.elf`（md5 `0d6094e95ba9c5d39367fb40fd8e7ec8`）+ `k618m9l.dtb`（md5 `4ef75bcab82b5457c740f5b9d41a43b6`）。日志 `board-m9l.log`（69848 B，无 Oops/panic）。测后 `hap.py off`。
- 改动：DTS 中断 cell 按 M3 已验证值改为 `GIC_SPI 128`（virq=15）；RNR_QUAD0..3 写 UBUS decode（win0 base=0/mask=0/attr=`0x000a1e02`，win1=`0x001e0000`/FPM/`0x00021902`）与 `tok[0x14]=1`、`tok[16..19]=8`；新增最小 host-bridge 微码 `docs/plans/M9-stage2-rnr-hb.S` → `bcm6858_rnr_hb_fw.h`（host 写 RNR_MEM 操作数，微码读/算 XOR+sum、拼 16B BE 描述符 W0..W3、写 done=0x11112222）；host 侧 S2-6a 校验。
- 关键实读：
  - `Stage2 S2-5 request_irq(15) rc=0`；`host ITR=1: ... irq_count=1`（GIC SPI128→virq15 生效，handler 写 ISR 清零）
  - `Stage2 S2-4 wake thr1 +50ms: PC_STS=0x0000003d PC=0x3d PROF=0x00004000 IDLE=0 THR=1 MEM[0x100]=0x5a5a1234`
  - `Stage2 S2-6a PASS: magic=5a5a1234/0000beef sum=6688aacc(exp 6688aacc) xor=444444cc(exp 444444cc) W0=048d0000(exp 048d0000) W1=00000100(exp 00000100) W2=84000000(exp 84000000) W3=00000000(exp 00000000) done=11112222(exp 11112222) hb=23243323->23410029`
  - `Stage2 S2-5 after hb probe: ISR=0 IER=0x3 ITR=0 irq_count=1`（探针 dma_wr ITR 仍未置位）
  - `Stage2 HALT(end) GLOBAL_CTRL=0x01ffe700 EN=0 PC_STS=0x0000003e`；CLKGATE restore[0..7] 与 IRQ cleanup 正常。
- 结论：host↔RNR_MEM 共享内存与 16B 描述符字段格式已验证；`dma_wr` 到 ITR 仍失败。

## 8. m9m — 探针 dma_rd/dma_wr 变体；RC_QUAD3 上电挂死（失败记录）

- TAG/镜像：`TAG=m9m`，`k618m9m.elf`（md5 `1db0d38bc0c62334ad81397231d150f6`）+ `k618m9m.dtb`（md5 `4ef75bcab82b5457c740f5b9d41a43b6`）。日志 `board-m9m.log`（56621 B，**挂死**，末行 [2.171] `Stage2 RNR_QUAD2+0x570 ... rb=0x000000c8`，板不可达）。
- 改动：hb.S 增加 4 个 `dma_rd`（`0x82d2a008/0x82d2a004/0x82d28000/0x82d00000` → MEM `0x178..0x184`，全用偶寄存器对 r12:r13 且 r13=0，flags=0x07）与 3 个 `dma_wr` ITR 变体（src 1 flags=0x00；src 0x01000000 flags=0x00；src 2 flags=0x17）；驱动补 RQ0..3 `routing_addr[32..35]`/`token[32..35]=1`（CFE route）并打印，RNR_QUAD 寄存器实读，BPCM 上电打印旧值。
- 事件：本轮出现 `Stage2 BPCM RC_QUAD3 dev=0x111 zone0 OFF old=... -> power-on -> 0x8c031d80 ON reset_state=1`；随后 q=3 访问 `RNR_QUAD3+0x570` 时总线挂死。m9a..m9l 该 zone 均 already ON，故为偶发冷启动态。
- 根因（vendor `shared/opensource/pmc/impl1/pmc_xrdp.c:45-160`）：仅置 zone `pwr_up_req/mem_pwr_ctl_en/dpg_ctl_en/blk_reset_assert` 不够，XC_QUAD 还需 `SR_CONTROL`（BPCM reg 10）复位释放：`read sr → sr &= 0xFFFFFF00 → write → read sr → sr |= 0xff → write`；`reset_state`(bit31) 仍=1 时访问该 quad 寄存器会挂总线。
- 处置（m9n）：新增 S2-1a2，读 RC_QUAD0..3 zone0，若 `reset_state=1` 做 SR_CONTROL toggle；若仍 `reset_state=1` 则从 `bcm6858_quad_ready` 剔除，RNR_QUAD+0x570 与 S2-5 RNR_QUAD 访问全部跳过（quad0 不可用则中止）。

## 9. m9n — RC_QUAD 防护 + ITR 修通（S2-5/S2-6a PASS）

- TAG/镜像：`TAG=m9n`，`k618m9n.elf`（md5 `9dfa7d9fa7df470bfeebb5fc9b3b87dc`，27938824 B）+ `k618m9n.dtb`（md5 `4ef75bcab82b5457c740f5b9d41a43b6`）。日志 `board-m9n.log`（72268 B，[3.55] `Run /init`，无 Oops/panic）。测后 `python3 .../hap.py off -> OK`，`192.168.1.254` closed / ping FAIL。
- 关键实读：
  - `Stage2 BPCM RC_QUAD0..3 dev=0x10e..0x111 zone0 already ON (0x2c001000 reset_state=0)`；`Stage2 RC_QUAD ready mask=0xf (quad0 OK)`（防护路径本轮未触发，但保留）。
  - `Stage2 S2-5 UBUS_SLV before/after: VPB_BASE=0x82d00000 VPB_MASK=0xffe00000 APB_BASE=0x82e00000 APB_MASK=0xffe00000`；`UBUS_MSTR0/1 EN=1 REQ_CNTRL=0x90030000 HYST=0x20002`。
  - `Stage2 S2-5 RQ0 CFE route: rte[32..35]=0->00000009/00000209/00000109/00000309 tok[32..35]=0->1`（RQ0/1）；RQ2/3 `=00000008/00000208/00000108/00000308`。
  - `Stage2 S2-5 RNR_QUAD0..3 UBUS_SLV[0..0x18]=000400ff/0/0/0/ffffffff/0/ffffffff`，ctrl `400=00018008(quad0)/0, 404=20073c8f(quad0)/0000000f, 440=00570021(quad0)/0, 500=00000020(quad0)/00000080, 570=000000c8`。
  - `Stage2 S2-4 MEM[0x170..0x18c] (dma_rd results): 00000000 00000000 ffe00000 82d00000 00000001 00000000 00000000 00000000`
    → `dma_rd 0x82d2a008=0xffe00000`（UBUS_SLV.VPB_MASK）、`0x82d2a004=0x82d00000`（VPB_BASE）、`0x82d28000=0x00000001`（UBUS_MSTR0.EN）、`0x82d00000=0`（RNR DMA 经 VPB 窗口不可达；UBUS_SLV 寄存器块可达）。**RNR→UBUS_SLV 主设备读通路 OK，字节序原样 LE。**
  - 探针三个 `dma_wr` 写 ITR 后（IER masked）`ISR=0x01000003`（bit0=src 1/flags0，bit1=src 2/flags0x17，bit24=src 0x01000000/flags0）、ISM=0、IER=0、ITR=0、irq_count=0；随后 unmask IER|3 → `ISR=0 IER=0x3 ITR=0 irq_count=1`（GIC SPI128→virq15 进 handler 并写 ISR 清）。
  - S2-6a 复验 PASS：`sum=6688aacc xor=444444cc W0=048d0000 W1=00000100 W2=84000000 W3=0 done=11112222 hb=23241641->23408346`；`HALT(end) EN=0 PC_STS=0x57`；cleanup 正常。
- **ITR 根因（m9j 失败 → m9n 打通）**：① `dma_wr` 64-bit 源/目标须用**偶寄存器对**（r12:r13 且 r13=0），m9j 把地址放奇数 r13 且未清零；② RNR_QUAD UBUS decode win0 未配（m9l 已补）；③ `dma_wr` 到 UBUS 为**原样字节序**（src 1→ITR bit0、src `0x01000000`→bit24，无 swap），flags=0x00 与 0x17 均成功；`dma_rd` flags=0x07；ITR 写即自清并把同位映射到 ISR（写 1 清）。
- 状态：**S2-5（ITR/ISR/GIC/中断）与 S2-6a（host↔RNR_MEM ring/16B 描述符闭环）均通过**。
- 下一步（S2-6b / S2-7）：BBH 注入尚未开始（research notes 不建议未初始化 BBH_RX/SBPM 时硬写）；需按 stock `data_path_init` 顺序初始化 BBH_RX core0 + SBPM + QM/Q0 后，再由 host ring 描述符驱动 thread1 把 64B 帧 `dma_wr` 入 BBH_TX/BBH_RX 并观察 BBH 状态/QM 中断；BBH_TX/RX、QM、FPM、SBPM 原始 reg dump 已在 m9j §1 与 m9n 日志 `SNAP` 段保存。另需复验 RC_QUAD3 偶发 OFF 的自动上电+SR 释放路径（已实现，待复现）。

## 10. m9o — S2-6 基线对照 + S2-6b 主机 QM doorbell 注入（q257）

- TAG/镜像：`TAG=m9o`，`k618m9o.elf` + `k618m9o.dtb`（同 m9n dtb md5 `4ef75bcab82b5457c740f5b9d41a43b6`），日志 `board-m9o.log`（[3.70] `Run /init`，无 Oops/panic）。测后 HA off -> OK。
- 改动（`bcm6858_xrdp_main.c`，约 +590 行）：在 S2-4 之后、`S2-6b end` 之前插入 `bcm6858_s2_6b()`：
  1. **只读基线对照**（QM / DQM / BBH_TX0 / BBH_RX0 / SBPM / QM runner group / q257 计数器）：先把 m9n 的 `SNAP` 变成逐字段解码，并核对 `ENABLE/RX ring/SBPM` 是否已是 stock 值；
  2. **按需补齐**：仅当 `BBH_RX0.ENABLE != 3` 才写 `ENABLE=3`，仅当 `SBPMCFG != 0xf` 才写 `0xf`，仅当 DQM `CFGB[q257].ENABLE==0` 才置 `0x80000000`；读 `SBPM.INIT_FREE_LIST` 确认 RDY=1；
  3. **FPM 池迁移（可回滚映射 `0xf000000 -> 0x38000000`）**：`QM.FPM_BASE_ADDR 0x000f0000->0x00380000`、`DQM.BUF_BASE 0x000f0000->0x00380000`、`BBH_TX0.DDRTM 0x0f000000->0x38000000`（DDRTMBASEH=0）、16 个 RNR core 的 `RNR_REGS_CFG_DDR_CFG` `0x002000f0->0x00200380`（保留 DMA_BUF_SIZE=2=512B，仅改 DMA_BASE=0x380）；动前先读后回落差异再写、写后读回；
  4. **最小注入实验**：FPM POOL4 分配一个 512B token（`POOL4=0x80d5c100 valid=1 ddr_pool=0 idx=0xd5c size=0x100` → `bn=0xd5c`，物理地址 `0x38000000+0xd5c*0x200=0x381ab800`），在 token 里放 60B 以太网帧头（dst=broadcast? 实际填 `ff:ff...`/src/ethertype 0x0800 + 46B payload），构造 16B CPU-TX 描述符（LE 内存字按 big-endian 字段布局：`W0=0xa8000000`(valid=1,first_level_q=160) `W1=0x0000003c`(len=60) `W2=0x04040000`(lan=1,wan_flow_source_port=1) `W3=0x00000d5c`(bn0=0xd5c)），经 **QM CPU PD 间接通路**（group0：`WR_DATA_0..3=0x610..0x61c` 写 4 个字、`CTRL=0x600` 写 `0x01010101`(queue_num=257,cmd=write=1)）敲门；轮询 `CTRL.DONE(bit24)`/`ERROR(bit25)`；读 QM 队列计数器（`QM_TOTAL_VALID_COUNTER=0x2000+2q*4`）与 DQM（`0x3000+2q*4`）、DQM `TOK_USED/PUSHED/POPPED`、BBH_TX0 调试计数器（0x700..）、BBH_RX0、SBPM、ISR/ISM/ITR/IER、irq_count；最后把 token 通过 FPM POOL4 释放回 free list 并读回。
- 关键结果（全部实读）：
  - RC_QUAD：4 个 quad 冷启动 `zone0=0x2c001000 ON=1 reset_state=0`，ready mask=0xf（无需 toggle）。
  - S2-5 / S2-6a 继续 PASS（sum/xor/W0..W3/done 全对）。
  - **初始化前基线**（均已是 stock/CFE 值，无需主机补写）：
    - `QM: ENABLE_CTRL=0x00000307 FPM_CTRL=0x00100100 FPM_BASE=0x000f0000 FPM_COH=0x00000000 DDR_SOP=0x00120000 CFGB[q257]=0x80000000 ctx[q257]=0x00000e00`
    - `DQM: FPM_ADDR=0x82a00200 BUF_SIZE=0x00000001 BUF_BASE=0x000f0000 TOK_USED=0x123 PUSHED=POPPED=0x13fec STATUS=0x00040000`
    - `BBH_TX0: DDRCFG=0x20200001 DDRTMBASEL=0x0f000000 DDRTMBASEH=0 PDBASE=0x00090000 PDSIZE=0x00080008 BBROUTE=0`
    - `BBH_RX0: BBCFG=0x00301216 ENABLE=0x00000003 SBPMCFG=0x0000000f MACMODE=0 RXRSTRST=0 RXDBGSEL=0 NONETH=0`（ENABLE/PKTEN/SBPMEN 已=1）
    - `SBPM: INIT_FREE_LIST=0x81ffc000 base=0x0 offset=0x7ff BSY=0 RDY=1 | +04=0x000fc000 +0c=0x810fc000 +28=0x00004000`
    - `QM runner: g0=0x00010100/0x00ff00a0/0x00002a40 g3=0x00010201/0x01000100 g4[q257]=0/0/0/0x00010000 g5[q258]=0/0/0/0x00010000` → **CPU TX runner group4/5 未被 CFE 配置**（`update_fifo_base` 仅默认值 0x10000，bb_id/task/pd_fifo 全 0），q257/q258 无 runner 线程消费；
    - `q257: TXTOTAL W0=0(pkts=0) W1=0(bytes=0) DQMV W0=0 W1=0`。
  - FPM 池迁移全部读回一致：`AFTER relocation: QM.FPM_BASE=0x00380000 DQM.BUF_BASE=0x00380000 BBH_TX0.DDRTM=0x00000000_38000000`；RNR q0c0..q3c3 全部 `0x00200380`（q0c0-c2 EN=1，其余 EN=0）。
  - 注入：`doorbell q257: CTRL=0x01010101 done=1 error=0 polls=0 | ISR=0 ISM=0 ITR=0 irq_count=0`；`TXTOTAL q257: pkts 0->1 bytes=0 | DQMV 0->1`；`DQM: TOK_USED 0x123->0x124(+1) PUSHED 0x13fec->0x13fed(+1) POPPED 不变`；`BBH_TX0_DBG: 00000000 00000000 00000000 deadbeef ...`（word3 恒为 `0xdeadbeef`，不可作判据）；`BBH_RX0/SBPM` 不变；**无中断**（因为 q257 CPU-TX runner 线程未运行，描述符被 QM 接收并计入 TXTOTAL/DQM pushed，但未真正由 runner 弹出并发送）；无挂死。
  - FPM 释放：`free POOL4 write=0x80d5c03c rb=0x80d5d100`（读回 token 索引 0xd5d size 0x100，即下一可用 token 指针），free 链更新成功。
- 结论：BBH_RX0/SBPM/QM 基础寄存器**CFE 已经初始化到 stock 值**；主机侧 QM CPU-TX 间接 doorbell 通路可用（DONE=1/ERROR=0，QM 计数与 DQM 计数+1）；未发中断/未出包的缺口在 **QM runner group4/5（q257/q258 CPU-TX 线程）未配置** 及 **FPM 池基址与本内核 DTB 保留区不一致（需迁移到 0x38000000）**。
- 下一步：让 RNR Core0 探针执行 dma_wr 向 BBH/QM 写测试值并 dma_rd 回读，验证 RNR 主设备到 BBH_TX/BBH_RX/QM 的通路；继续冷启动复验 RC_QUAD3；后续按 stock 配 qm_rnr_group_cfg(group4/5) 观察 POPPED 变化/出包。

## 11. m9p — RNR→BBH/QM 注入探针（失败轮；根因=线程已 spinning 无法重启）

- TAG/镜像：`TAG=m9p`，`k618m9p.elf`（md5 `78a52c898e127a6593758c74cad851e1`）+ `k618m9p.dtb`；日志 `board-m9p.log`（[3.70] `Run /init`，无 Oops/panic）。测后 HA off -> OK。
- 改动：新增微码 `docs/plans/M9-stage2-rnr-inj.S`（`rnr-asm.py asm ... -f c --pad-words 64 --symbol bcm6858_rnr_inj_fw` → `bcm6858_rnr_inj_fw.h`，52 active words）；driver 加 `bcm6858_s2_6b_rnr_inj()`：读 `BBH_RX0.RXDBGSEL(0x6c)`/`BBH_TX0.DBGSEL(0xb4)` 默认值→按位翻转得探测值 5/0x15，预置到 RNR MEM `[0x1a4]/[0x1a8]`，清 EN 停 Core0、载 inj 固件到 INST、写 CNTXT r16=entry、EN=1、wake thread1，然后读 RNR MEM 与 BBH_RX0/RXDBGSEL、BBH_TX0/DBGSEL 及 ISR/ITR 并恢复原值。
- 结果（失败，但信息量足）：
  - RC_QUAD：4 quad 仍 `reset_state=0`，ready mask=0xf（m9o/m9p 连续 2 次冷启动正常）。
  - S2-6b 全部保持 PASS（doorbell done=1、TXTOTAL+1、DQM+1、FPM free ok）。
  - RNR-INJ：halt 阶段 `GCTRL 0x01ffe701 -> 0x01ffe700 PC_STS=0x59 PROF=0x00004000 IDLE=0 polls=1000`（清 EN **未 halt**，IDLE 始终 0）；wake 后 `started=0xa5a56b6b done=0 PC_STS=0x58 PROF=0x4000`，dma_rd 结果全 0，host 读 RXDBGSEL/DBGSEL 仍 0，IRQ 0；`HALT(end) PROF=0x4000`。
  - 根因：Core0 自 S2-4 起在 **thread1 中跑 hb 固件的 `spin: jmp spin` 循环**（`PROF=0x4000`：THR=1、IDLE=0），清 EN 不能抢占 ACTIVE 线程，因此新固件从未执行（`MEM[0x1a0]=0xa5a56b6b` 是 host 预置的假象）。RNR 没有 reset/abort 寄存器；stock 的 EN=0→IDLE 只在 thread 处于空闲（IDLE=1）时成立（S2-2a 时 IDLE 已=1，waited=0）；wake+CNTXT r16 只在 thread 空闲时从 entry 启动一次，一旦固件进入自旋就无法再次唤醒。
- 修正：**把 inj 探针并入 hb 固件**（一次 wake 同时完成 S2-6a 与 RNR→BBH/QM 注入），另把 `bcm6858_rnr_inj_fw.h` 与单独注入函数删除，改为 `bcm6858_s2_6b_rnr_inj_report()` 只读回结果并恢复 debug-sel；详见 m9q。

## 12. m9q — RNR→BBH/QM 注入探针并入 hb 固件（PASS）+ 冷启动第 4 轮

- TAG/镜像：`TAG=m9q`，`k618m9q.elf`（md5 `9a2bde6f563eb72060d9618ee09f7760`，27938824 B）+ `k618m9q.dtb`；日志 `board-m9q.log`（[3.5] 进 init，无 Oops/panic）。测后 HA off -> OK。
- 改动：
  - `docs/plans/M9-stage2-rnr-hb.S`：在 done flag 之后、heartbeat spin 之前加入 inj 块（st.w `0xa5a56b6b`→MEM[0x1a0]；`dma_rd` 0x82d0203c→[0x1b0]、0x82d0002c→[0x1b4]、0x82100030→[0x1b8]；`dma_wr` [0x1a4]→0x82d0206c、[0x1a8]→0x82d000b4；最后 st.w `0x22223333`→[0x1ac]）；重汇编 `rnr-asm.py asm docs/plans/M9-stage2-rnr-hb.S -o /tmp/hb.h -f c --pad-words 128 --symbol bcm6858_rnr_hb_fw` → **137 active words / 548 B**，写入 `bcm6858_rnr_hb_fw.h`（`#include <linux/types.h>`）。
  - `bcm6858_xrdp_main.c`：删除 `bcm6858_rnr_inj_fw.h` 及单独注入函数；改 `bcm6858_s2_6b_rnr_inj_report()` 仅读回；S2-4 保存 RXDBGSEL/DBGSEL 默认值并算探测值（0→5、0→0x15），清 MEM 0x1a0..0x1bc 后预置 [0x1a4]=5、[0x1a8]=0x15（固件自行读取），S2-4 成功后 `udelay(2000)` 再 verify；S2-6b 末尾打印结果并恢复。
- 结果（**RNR 主设备到 BBH/QM 读写通路 PASS**）：
  - `RNR-INJ fw (hb+inj): started=0xa5a56b6b(exp a5a56b6b) done2=0x22223333(exp 22223333)`
  - `RNR-INJ dma_rd (pre-relocation): BBH_RX0.ENABLE=0x00000003(exp 3) BBH_TX0.DDRTM=0x0f000000(exp 0f000000) QM.FPM_BASE=0x000f0000(exp 000f0000)`
  - `RNR-INJ dma_wr: RXDBGSEL host_rb=0x00000005(exp 5) BBH_TX.DBGSEL host_rb=0x00000015(exp 0x15)`，随后 `restore: RXDBGSEL=0x00000000 BBH_TX.DBGSEL=0x00000000`
  - S2-6a 仍 PASS；S2-6b 主机 doorbell 仍 PASS（doorbell done=1 error=0 polls=1、TXTOTAL+1、DQMV+1、DQM PUSHED+1 TOK_USED+1、FPM free ok、无 IRQ）。
  - RC_QUAD：4 quad 全 `sr=0xffffffff zone0=0x2c001000 ON=1 reset_state=0`，ready mask=0xf（**冷启动连续第 4 轮正常**，toggle 路径未触发）。
  - 观察：S2-6b 主机读取 `BBH_RX0.RXDBGSEL=0x5`（因 hb+inj 固件先写了再被 S2-6b 读到），说明注入值在真实硬件寄存器中生效、非读回假象。
- 结论：RNR Core0 固件（thread1，wake+CNTXT r16=0x180000）可执行 `dma_rd/dma_wr` 访问 BBH_TX0/BBH_RX0/QM 寄存器；主机 QM CPU-TX 间接 doorbell 与 DQM 记账可用；BBH_RX0/SBPM/QM 基础配置已由 CFE 初始化到 stock 值。

## 13. m9r — 同镜像复跑冷启动第 5 轮（PASS）

- 镜像复用 `k618m9q.{elf,dtb}`（无重编译），日志 `board-m9r.log`：`RC_QUAD ready mask=0xf`（reset_state=0，第 5 轮）、S2-6a PASS、`RNR-INJ` 全部 PASS（started/done2、dma_rd 3/0f000000/000f0000、dma_wr host_rb 5/0x15、restore 0/0）、进 init、无 Oops/panic。测后 HA off -> OK。
- **RC_QUAD3 冷启动统计（m9n 防护版起）**：m9n/m9o/m9p/m9q/m9r = **5/5 次冷启动 4 quad 均 ON(reset_state=0)，0 失败 0 挂死**；但 `reset_state!=0` 时的 SR_CONTROL toggle+轮询恢复代码路径在板上**尚未被真实触发**（5 轮都走 "already ON" 分支），仅代码审阅通过。早期 m9m 挂死轮为无 ready mask 版本。

## 14. 当前缺口与下一步

1. **QM runner group4/5（q257/q258 CPU-TX 线程）未配置**：`g4/g5` 全 0（仅 upd_fifo_base=0x10000），doorbell 后 `POPPED` 不变、`BBH_TX` 无包、无中断；需按 stock `data_path_init.c:2157-2178` 配 `qm_rnr_group_cfg`（bb_id=2，q257 task=CPU_TX_UPDATE_FIFO_EGRESS_THREAD、q258 task=INGRESS，pd_fifo_base=0x490/upd=0x478 等需对照 CFE g0/g3 值确认）后再观察 POPPED/发帧/ITR。
2. **FPM 池基址迁移**：本内核 DTB 保留区在 `0x38000000`（128MiB），CFE 旧配置 `0x0f000000`；S2-6b 已用 `QM.FPM_BASE/DQM.BUF_BASE/BBH_TX.DDRTM/16×RNR CFG_DDR_CFG` 迁移并读回一致，需决定是否落到 DTS/`data_path_init` 正式路径（`FPM_COHERENT_BASE=0` 暂未改，`RNR` q0c0-c2 原为 `0x002000f0`）。
3. **BBH_RX 真实收包**：SBPM 已 RDY=1、BBH_RX0 ENABLE=3/SBPMCFG=0xf，但尚未构造 RX ring 描述符（PDBASE 0x90000）与 host→BBH_RX 帧注入；需按 s2c-research 的 RX 路径清单补齐。
4. **到 LAN1 ping**：缺 QM runner q257 出包、MAC/port 使能、DTS layout/驱动 netdev 化等；见 s2c-research 缺口清单。
5. **RC_QUAD3 reset_state=0 兜底路径**：5 轮未触发，无法证明 toggle 恢复有效；如再遇偶发 OFF，按日志要求记录 SR_CONTROL/dev/zone。
