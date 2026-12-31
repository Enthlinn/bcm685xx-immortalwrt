# M8 LAN1(5G) 路线 C 只读探测（m8l1w1 C 阶段，p184）

Task: `tree-0e595e7135bff284` / `lan1-5g`（lead 指派，只做 C0/C1 只读探测并停下等 lead 决定 B/A）。
范围：M8 树（`port/xrdp/`、`port/owrt-test/`）——**未改 M9 树**，未改 lane/QM/BBH 写路径，未做 B/A 代码。
硬件：BGW320-505（BCM96858/6858）；用户已把 WAN-5G 线接到 Windows USB 5G 网卡，目标为外壳 **LAN1(5G)** = lport **port4** / XLMAC0_0_10G / BBH_TX4 `0x82d10000` / BCM54991L（EXT3）PHY addr `0x1e`。

---

## 0. 结论（TL;DR）

1. **p184 只读探针成功上板并完成 C0/C1 清单 1–6 全部读值**（一次冷启成功；此前另一次冷启因漏传 `lport_ports=0` 触发 C22 崩溃，见 §2）。
2. **Mux 与 MAC 已由 CFE 配好，PHY ID 正确但链路未起、固件未跑，BBH/DS/QM 数据面未配**：
   - `LPORT_CNTRL = 0x210` ✓（`GPORT_SEL_4=1` + `P4_MODE=1`，port4 = XFI）。
   - `XLMAC4` 已配置：`CTRL=0x5003`（tx_en/rx_en/sw_link=1）、`MODE=0x40`（speed=4，10G/XGMII）、`RX_MAX=0x5ee`(1518)。
   - `BBH_TX4`（0x82d10000）**未按预期初始化**：`RNRCFG1=0`、`RNRCFG2=0`（无 runner task 绑定）、`DDRTMBASEL=0`、`PDBASE=0x80000`/`PDSIZE=0x70007`（期望 `0x90000`/`0x80008`）、`DDRCFG@0x00c=0x40400000`（期望 `0x20200001`）、`SBPMCFG@0x028=0xc02`（唯一与期望一致）、全部 DBG 计数为 0。
   - `BBH_RX4`（0x82d12000）未启用（`PKTEN=0`、`SBPMEN=0`、`VIQ=0`；各 `bbh_rx[0..7]` 的 `pkten` 均为 0）。
   - C45 读 PHY `0x1e`：**dev1 reg2/3 = `0x3590:0x5085` = BCM54991L**（C45 两相读成功，dev1 reg0=`0x8000`）；但 `dev 0x1e reg 0x400d = 0x0000`（**link=0、speed mode=0；且 `0xc000` 固件 CRC/vote 位 = 0，非 0x4000**）、`0x4037 = 0x0000`（cmd 接口无握手/固件未运行）、`0x400e = 0x0000`、`0x4005 = 0x8009`（= CFE 最后一次失败的命令码）。即 **CFE 上传 54991L 固件超时失败（串口：`Failed to execute cmd code: 0x8014 / 0x8009`），PHY 固件未执行**。
   - CFE 启动日志里 `Detecting BCM848xx PHYs...` 全为 N/A（没有识别到任何 8488x/5499x 外置 PHY），`No active ports`，随后只报 **Port 1（LAN4）`Link Up 1000 Mbps Full duplex`**；**没有 Port 4 / XFI / 54991 的 link 行**。
   - `RX_FLOW[295]` / `DS schedq` / `QM q160`：见 §3.5——**RX_FLOW_TABLE[295] 有值（raw=0x9a12）**，DS schedq[0..6] 为 CFE 默认 7 项；**QM/DQM 读回 0xdeadbeaf（无效）**，不能据此判 q160 占用（限制，不是结论）。
3. **路线判断（供 lead 决策，不代做 B/A）**：CFE 没有把 LAN1-5G 的 PHY 固件/SerDes 与 port4 数据面（BBH_TX4/RX4/RNR/DS/QM） bring up。按 `M8-lan1-5g-recon.md` §3：`0x400d` 无 link → **需路线 A**（xrdp 树内带 `lport_drv/serdes_access/merlin_direct_access/lport_mdio` + `phy_drv_ext3.c`/`bcm54991_b0_firmware.h`：mux→Merlin SerDes(core0 lane1)→C45→EXT3 Blackfin 固件上传/关 EEE→link），并且还需叠上 **B 的 data_path 表初始化**（BBH_TX4 的 PDBASE/PDSIZE/RNRCFG/DDRTM，BBH_RX4，DS/QM/flow295，netdev/DTS `port@4`）；路线 C 单独无法通。
   - 另：CFE 的 `data_path_init_basic: Restore HW configuration done. rc=0`（11745 entries）**并未**把 BBH_TX4/RX4/RNRCFG 恢复成期望值（实例 4 保持全 0/默认），说明恢复表只覆盖已经配置过的端口 1..3 相关项或按端口 mask 跳过 port4。
4. 附注/发现：`bcm_lport_phys.ko` 的符号表中 **`lport_mdio45_rd` 是 `T`（已导出）**、`lport_mdio45_wr` 亦为 `T`；`lport_serdes_init`/`lport_init_driver` 为 `t`（未导出，仅模块内可见）——与 recon §1 一致（对 C 阶段无影响）。本探针用自写两相 C45（写 LPORT MDIO CMD/CFG）而非直接调导出函数。

---

## 1. 产物与可复现构建（p184）

| 文件 | 大小 | md5 | sha256 |
|---|---|---|---|
| `port/owrt-test/k618p184.elf` | 43,425,800 | `fbd962bfa228506fd8bd36ab42d6b13d` | `eef75c2f8cc10dcd9d8aaf404eebd6c1652b72ecae0c12bf7560107a51eade56` |
| `port/owrt-test/k618p184.dtb` | 7,661 | `3e9ecab17c3cfdecfec12f151f0342bc` | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` |
| `port/xrdp/xrdp_m3_probe.ko`（stripped，嵌入镜像） | 1,657,560 | `bf05a547aaacf68f4014b63d4deee5d7` | `9ce012a21c442fbe56056474268cf6e0ced0b510d9856f8848f90082c52e400f` |
| `port/xrdp/m3-build/xrdp_m3_probe.ko`（unstripped，.#43 构建） | 6,694,664 | `f4b24907d70d25c5789779523d4cf019` | `7566d2e52f72f07752a0476db3ad0a5e7466216ecb7e8cce6fb715c8e5fa3320` |

- 基础镜像：`k618p182.elf`（md5 `e73fbd3a9c80b75f7aa3405867184200`）+ `k618p182.dtb`（= `k618p180d.dtb`，loglevel=4；DTB 未改）。注入方式：用 `port/owrt-test/repack_m3.py` 替换 initramfs 内 `lib/modules/6.18.69/xrdp_m3_probe.ko`（不增删条目；新归档 799 entries、raw 28,679,872、padded 28,680,192、update `__initramfs_size` 28,658,688→28,680,192、容量 31,570,436 余 2,890,244）。
- 构建脚本：`port/owrt-test/p184_build.sh`（模块 → strip-debug → 复制 DTB → repack；日志 `port/owrt-test/logs/p184-m3-build.log`）。本镜像的构建命令等价于：
  ```
  make -C <immortalwrt/build_dir/.../linux-bcm6858_generic/linux-6.18.69> M=$PWD MO=$PWD/m3-build \
       XRDP_BUILD_M3=1 ARCH=arm64 CROSS_COMPILE=<.../aarch64-openwrt-linux-musl-> \
       STAGING_DIR=<.../target-aarch64_cortex-a53_musl> modules
  aarch64-openwrt-linux-musl-strip --strip-debug m3-build/xrdp_m3_probe.ko -o xrdp_m3_probe.ko
  python3 repack_m3.py ../xrdp/xrdp_m3_probe.ko -b k618p182.elf -o k618p184.elf
  ```
- 代码改动（`port/xrdp/xrdp_m3_probe_main.c`，仅只读探针）：
  - 新增模块参数 `xfi_probe`（`:478-480`，default 0）与函数 `xrdp_m3_xfi_probe()`（约 `:7020-7270`，含 `xrdp_m3_xfi_c45_rd()` 两相 C45 helper）；在 `xrdp_m3_diag_all()` 的 `"stage4"` 分支里、READ-ONLY DIAG 打印末尾按 `if (xfi_probe)` 调用。
  - 本轮同时补了 `rc_pb0, rc_ps0` 两个未声明变量（编译错误修复，仅影响 diag87 块）。
  - **注意**：`diag` 参数默认 `true`（`:194`），所以 `stage=4` 本身就会打印一轮 READ-ONLY DIAG（含 `rx_flow[289..295]`、`def_flow core4`、QM q160..163 等）；`xfi_probe=1` 再追加一组 XFI-PROBE 行。
- 部署：`/mnt/c/tftproot/k618p184.{elf,dtb}` 与 router `root@192.168.6.2:/tmp/tftp/`（md5 校验一致）。
- 上板脚本：`port/owrt-test/logs/board-p184-boot.py`（= `/tmp/p184_boot.py`，archiver `serial.log`→`/tmp/serial_p184.log` + `p125_boot.py TAG=p184 DTB=k618p184.dtb ELF=k618p184.elf`）；串口 helper `port/owrt-test/logs/board-p184-sh.py`（= `/tmp/p184_sh.py`）。

---

## 2. 上板过程（2 次冷启）

### 2.1 冷启 #1（12:29，失败：漏参数崩溃）
- 启动成功到 `root@ImmortalWrt:~#`；CFE 串口日志见 `port/owrt-test/logs/board-p184.log:455-520`（详见 §4）。
- 操作：`dmesg -c; insmod bcm_lport_phys.ko` rc=0；**`insmod xrdp_m3_probe.ko stage=4 xfi_probe=1`（漏 `lport_ports=0`）** →
  ```
  Unable to handle kernel access to user memory outside uaccess routines at virtual address 000000008013d400
  Internal error: Oops: 0000000096000004 [#1] SMP
  Call trace:
   ag_drv_lport_mdio_control_get+0x1c/0x88 [bcm_lport_phys] (P)
   lport_mdio22_rd+0x4c/0x274 [bcm_lport_phys]
   bus_6858_lport_c22_read+0x10/0x20 [bcm_lport_phys]
   xrdp_m3_diag_all+0x1050/0x126c [xrdp_m3_probe]
   xrdp_m3_probe_init+0x26e4/0x2c40 [xrdp_m3_probe]
  Kernel panic - not syncing: Oops: Fatal exception
  ```
- 原因：`lport_ports` 默认 `0x1`（`:166`），`xrdp_m3_diag_phy_scan()` 只在 `!lport_ports` 时跳过；stage4 不跑 `lport_init_driver()`（LPORT RU 块未 remap，`bcm_io_block_address[LPORT_IDX]` 仍是物理 `0x8013d400`）→ C22 访问未映射物理地址崩溃。历史同型：`docs/plans/M8-coex-e1.md` p157a（`lport_ports=0 + diag=1`）。
- **教训/建议（供 B/A 阶段修）**：`xrdp_m3_diag_phy_scan()` 应改为同时要求 `ctx.remapped` 或 LPORT RU 块已 remap 后再跑 C22；或 stage4 默认 `lport_ports=0`。本轮只做探针，未改默认行为。
- 存档：`port/owrt-test/logs/board-p184-crash1-serial.log`（297,266 B）、`board-p184-crash1-boot.log`（29,411 B）、`p184-crash1-console.txt`（7,043 B）。

### 2.2 冷启 #2（12:48，成功）
- 先 `hap.py off`，等 12 s 再上电；冷启到 shell 后：
  ```
  dmesg -c
  insmod bcm_lport_phys.ko                                  # rc=0
  insmod /lib/modules/6.18.69/xrdp_m3_probe.ko stage=4 xfi_probe=1 lport_ports=0
  # XFI_RC=0；dmesg | grep -c XFI-PROBE = 34
  ```
- 启动时自动已载模块：`bcm_support_probe`、`bdmf_probe`、`dhd`（`xrdp_m3_probe`/`bcm_lport_phys` 未自动载）。
- `ip link`：仅 `lo`、`wl0`、`wl1`、`wl2`（stage4 `netdev_mode=0`、`lport_ports=0`，未建 m3lan1，符合预期）。
- 随后通过串口用 `p184_sh.py` 采集 `lsmod`、`/proc/kallsyms` grep、`ip link`、`dmesg` grep，均记入 `port/owrt-test/logs/board-p184-probe-session.log`。3 次抓取后板子保持开机（未做 HA off 前已停；收尾见 §6）。

---

## 3. C0/C1 清单逐项读值（全部来自 p184 冷启 #2，`dmesg` 81.66x s）

> 原始完整 dmesg：`port/owrt-test/logs/board-p184-dmesg-console.txt`（51,039 B，含 `XFI-PROBE` 34 行 + READ-ONLY DIAG）；参数行见该文件 `:2`（`stage=4 xfi_probe=1 lport_ports=0` 等）。VA：`lport_va=0xffff800082ce8000`、`xrdp_va=0xffff800084000000`（= phys `0x82000000`，来自 vendor `6858_map_part.h:132-133`；LPORT phys `0x80138000` size `0x6000`，`:112-113`），`bbh_tx4 va=0xffff800084d10000`（phys `0x82d10000`）、`bbh_rx4 va=0xffff800084d12000`（phys `0x82d12000`）——均已在 XRDP 0xE51000 窗口内映射，**无需改 DTS**（M8 的 XRDP 块是 0x82000000 起的 0xE51000 总窗口，不是 M9 的单 reg `0x2000`）。

### 3.1 LPORT_CNTRL（`lport+0x4000`）
```
XFI-PROBE 1) lport_cntrl@+0x4000=0x00000210 gport_sel[7:0]=0x10 p0_mode=0 p4_mode=1 timeout_rst_dis=0 (next+4=0x00010100)
```
- **0x00000210** ✓ 与期望一致：bit4 `GPORT_SEL_4=1`（port4 走 SERDES/XFI）、bit9 `P4_MODE=1`（XGMII）。相邻 `+0x4004=0x00010100`。

### 3.2 XLMAC4（`lport+0x2000`）
```
XFI-PROBE 2) xlmac4@+0x2000 CTRL=0x00005003(tx_en=1 rx_en=1 soft_rst=0 sw_link=1 link_sel=0) MODE=0x00000040(hdr=0 speed=4) CONF_HI@+0x5204=0x00000000
XFI-PROBE 2) xlmac4 TX_CTRL=0x0000c813 TX_SA=0x00000000 RX_CTRL=0x00002400 RX_SA=0x00000000 RX_MAX=0x000005ee(size=1518) PAUSE=0xffe1c000 EEE=0x00000000
```
- CTRL=0x5003（bit0 TX_EN=1、bit1 RX_EN=1、bit12 SW_LINK=1、bit13 LINK_SEL=0、bit6 SOFT_RESET=0）；MODE=0x40（speed 字段=4，10G/XGMII，hdr=0）；RX_MAX=0x5ee=1518（与 M8/M9 的 1522 期望略不同，CFE 默认 1518）；TX_CTRL=0xc813；RX_CTRL=0x2400；PAUSE=0xffe1c000；EEE=0；CONF_HI=0（XLMAC4 高 32 位配置 0）。**说明 CFE 已按 XFI/10G 模式初始化 XLMAC4**。

### 3.3 BBH_TX4（`0xffff800084d10000` = phys `0x82d10000`）
AG 解码与 raw 读（两套均打印，互为对照）：
```
XFI-PROBE 3) bbh_tx4 va=0xffff800084d10000 mactype rc=0 type=0 | ddr rc=0 bufsize=0 byteresul=0 ddrtxoffset=0 hnsize=64/64 | rnrsrc rc=0 0/0 | rnrcfg1 rc=0 tcont=0x0 skb=0x0 | rnrcfg2 rc=0 ptr=0x0 task=0
XFI-PROBE 3) bbh_tx4 sbpmcfg rc=0 freenocntxt=0 specialfree=1 maxgn=12 | ddrtmbasel rc=0 addr0=0x0 addr1=0x0 | dfifoctrl rc=0 psram=64 ddr=256 psrambase=256
XFI-PROBE 3) bbh_tx4 lan pdbase rc=0 0x0/0x8 pdsize rc=0 0x7/0x7 pdwkuph rc=0 1/1 pd_byte_th rc=0 0x180/0x180 en=0 pdempty=1 txthresh=0x1/0x1 eee=0 ts=0
XFI-PROBE 3) bbh_tx4 txrstcmd rc=0 cntxt=0 pd=0 dma=0 sdma=0 bpm=0 sbpm=0 ok=0 ddr=0 sram=0 skb=0 sts=0 req=0 msg=0 gnxt=0 fbn=0 | dbgsel rc=0 0
XFI-PROBE 3) bbh_tx4 clk_gate rc=0 bypass=1 timer=15 ka_en=0 ka_intrvl=2 ka_cyc=15 | dbgcnt rc=0 srampd=0 ddrpd=0 pddrop=0 stscnt=0 stsdrop=0 msgcnt=0 msgdrop=0 gnxtnull=0 lenerr=0 aggrlenerr=0 srampkt=0 ddrpkt=0 flshpkts=0
XFI-PROBE 3) bbh_tx4 raw: 000=00000000 004=00000000 008=00000000 00c=40400000 010=00000000 018=00000000 020=00080000 024=00080000 028=00000c02 02c=00000000 034=00000000 03c=10040040
XFI-PROBE 3) bbh_tx4 raw: 040=00000000 044=00000000 048=00000000 0b0=00000000 0b4=00000000 0b8=0f200f01 400=00080000 404=deadbeef 450=00070007 454=deadbeef
XFI-PROBE 3) bbh_tx4 raw: 500=00000101 504=deadbeef 550=01800180 554=deadbeef 600=00000000 604=00000001 608=00010001 60c=00000000 610=00000000 700=00000000 704=00000000 708=00000000 710=00000000 728=00000000 730=00000000 738=00000000
```
对照 recon §5 #3 期望（M9 正常端口 BBH_TX1/2 的值）：

| 字段 | 期望（M9/参考） | p184 BBH_TX4 实读 | 判读 |
|---|---|---|---|
| `0x00c` DDRCFG | `0x20200001` | `0x40400000` | 未按期望配置（近似复位值） |
| `0x010` RNRCFG1 | `0x545` | `0x00000000` | 未配（无 tcont/SKB） |
| `0x018` RNRCFG2 | `0x503a9`/`0x603aa`（带 task） | `0x00000000` | **无 runner task 绑定** |
| `0x020/0x024` DMACFG | `0x100420`/`0x100420` | `0x00080000`/`0x00080000` | 未配 |
| `0x028` SBPMCFG | `0xc02` | `0x00000c02` | ✓（仅此项一致） |
| `0x02c` DDRTMBASEL | `0x38000000` | `0x00000000` | 未迁 DDRTM |
| `0x03c` DFIFOCTRL | `0x12047c5e` | `0x10040040` | 显式不同 |
| `0x400` PDBASE | `0x90000`（FIFOBASE0=0,FIFOBASE1=9） | `0x00080000`（0/8） | **不同** |
| `0x450` PDSIZE | `0x80008`（8/8） | `0x00070007`（7/7） | **不同** |
| `0x500` PDWKUPH | `0x101`? | `0x00000101` | 同量级 |
| `0x550` PD_BYTE_TH | `0x01800180` | `0x01800180` | ✓ |
| `0x600` PD_BYTE_TH_EN | `0x0`/`1` | `0` | — |
| `0x604` PDEMPTY | `1` | `1` | ✓（空） |
| `0x608` TXTHRESH | `0x490100` | `0x00010001` | 不同 |
| `0x60c/0x610` EEE/TS | `1/1` | `0/0` | 未配 |
| `0x0b0` TXRSTCMD | `0` | `0` | 未在复位 |
| `0x0b8` CLK_GATE | `0x0f200f01`（bypass=1） | `0x0f200f01` | ✓ |
| `0x700..0x738` DBG 计数 | 有历史值 | 全 0 | 从未发过包 |
| `0x404/0x454/0x504/0x554` | — | `deadbeef` | 这些偏移在该实例读回总线默认 `0xdeadbeef`（不可用/保留） |

### 3.4 BBH_RX4（`0xffff800084d12000` = phys `0x82d12000`）
```
XFI-PROBE 4) bbh_rx4 va=0xffff800084d12000 raw 000..03c: 00000000 00000000 00000000 00000000 00000000 00000000 00000000 00000000 00000810 40404040 06000600 06000600 00000000 00001000 00000000 00000000
XFI-PROBE 4) bbh_rx4 raw 040..07c: 00000000 00000020 00000000 deadbeef 00000000 00000000 00000000 00000000 00000000 0000000f 00000000 00000000 00000000 00000000 0f200f01 deadbeef
```
- DIAG `bbh_rx[0..7]`: 全部 `pkten=0 sbpmen=0(rc_en=0) cfg_rc=0 disp_bb=0 sbpm_bb=0 viq=0/0 sop=0 flowth=32 pkt_max=1536×4`。
- 判读：**BBH_RX4 未启用**（PKTEN/SBPMEN=0、VIQ=0、`0x20=0x810` 等为复位默认值）。驱动 stage3/4 未去初始化 BBH_RX（M8 主线仅用其做 DIAG 读）；CFE 也未配置它。

### 3.5 RX_FLOW[295]、DS schedq、QM q160
- **RX_FLOW_TABLE[295]**（`def_flow core4`，context 表在 DDR `rnr_core4@0xffff800084300000`，**该 context 表在本次 load 未映射/未加载**，见下）：
  ```
  DIAG def_flow rnr_core4@0xffff800084300000: 0x1a90 hi=0xdb62f773 lo=0x47ec0a4f -> ddr_addr=0xdb62f77347ec0a4f (context table NOT mapped in this load)
  DIAG def_flow core4 RX_FLOW_TABLE[295] @0xffff80008430124e raw=0x9a12 vport=2 dest=0 exc=1 cntr=154
  DIAG def_flow core4 RX_FLOW_TABLE[289] @0xffff800084301242 raw=0x3111 vport=2 dest=0 exc=0 cntr=49
  DIAG def_flow core4 RX_FLOW_TABLE[291] @0xffff800084301246 raw=0x248e vport=17 dest=1 exc=1 cntr=36
  DIAG def_flow core4 RX_FLOW_TABLE[293] @0xffff80008430124a raw=0x1bc5 vport=24 dest=1 exc=0 cntr=27
  DIAG def_flow core4 RX_FLOW_TABLE[287] @0xffff80008430123e raw=0xf991 vport=18 dest=0 exc=0 cntr=249
  ```
  - `RX_FLOW_TABLE[295] raw=0x9a12 → vport=2, dest=0, exc=1, cntr=154`：**表项有非零值（CFE 残留/其他端口语义），不是我们在 M9 用的 `0x2000`（vport4 目标 CPU）**；`rx_flow` 读取函数打印 `dest=1 vport=31 cntr=255`（沿用 M8 驱动 `xrdp_m3_diag_rx_flow` 的解读；`[287]` 为 0/0/0）——两套解读来自不同寄存器/解码路径，**需 B/A 阶段用 CFE 恢复表 + 写前读回再次确认 295 的精确位域**。
  - `xfi_probe` 中的 `def_flow[295]/[287] xfi-probe: context table not mapped in this load` 是同一个 context 未映射提示（`def_flow` 依赖的 DDR context 表要 `def_flow=1` 的映射/分配才可用；stage4 只读不分配）。**结论：295 现值不可作为“已被占/空闲”的可靠依据，B 阶段需按 `m9-multiport-recon.md` §5.1 写 `RX_FLOW[295]=0x2000`（vport4）前先读回确认，并同步 `RX_DEFAULT_FLOW` 上下文**。
- **DS schedq**（`@core0+0x1800=0xffff800084201800`，160×8B）：
  ```
  schedq[0]: 10 04 04 01 00 01 00 00 | prefetch=0 block_type=0 enable=0 bbh_q=4 ...
  schedq[1]: 30 01 01 01 00 01 00 00 | ... bbh_q=1 ...
  schedq[2]: 10 02 02 01 00 01 00 00 | ... bbh_q=2 ...
  schedq[3]: 10 03 03 01 00 01 00 00 | ... bbh_q=3 ...
  schedq[4]: 10 00 00 01 00 01 00 00 | ... bbh_q=0 ...
  schedq[5]: 10 05 05 01 00 01 00 00 | ... bbh_q=5 ...
  schedq[6]: 10 06 06 01 00 01 00 00 | ... bbh_q=6 ...
  schedq[7]: 00 00 00 00 00 00 00 00
  ```
  **raw 字节**：CFE 默认表（index 0..6 非零、[7] 起全 0）；注意本探针打印的 `prefetch=0/block_type=0/enable=0` 解码位域与 raw 不符（raw byte1 `0x01/0x30` 明显含使能位，探针的解码字段偏移写错了——**以 raw 字节为准**，不是硬件问题）。**q160 对应 schedq[0]**（`schedq[0]` 已非零且 qbitmask=0x1，说明 CFE 默认表可能已把 idx0 当作 q160 项，但这是全局默认表，不等于 port4 已绑定；B 阶段需要确认/重写 schedq[0] 的字段）。
- **QM q160..q163**：`DIAG xfi-probe QM q160/q161/q162/q163` 全部读回 `total_valid/dqm_valid/drop = 3735928495 (0xdeadbeaf)`，`raw f@054=deadbeaf`、`ctx raw@a80..a8c=deadbeaf`，`ag_drv_qm_* rc=0`。即 **stage4 下 QM/DQM 寄存器的 AG/raw 读均返回 0xdeadbeaf**（与 M9 的 QM 读值不同；本 load 未走 `data_path_init`/QM 初始化，或 `QM_BLOCK.addr[0]` 指向不对）。**不能用此判 q160 占用/状态**；仅记录限制（同时 q160 落在 QM group0 160..255 内，M9 侧 `schedq idx=q-160=0` 成立）。

### 3.6 MDIO C45（`phy 0x1e`）与 PHY 寄存器
两相读：先写 CMD=devad/reg 相位（`0x03c...`，busy=1），再读数据相位（`0x0fc...`），`lport_mdio` before/after：
```
XFI-PROBE 6) lport_mdio before: cfg@+0x5404=0x000020c1 cmd@+0x5400=0x08991000 data@+0x5408=0xdeaddead
XFI-PROBE 6) phy 0x1e dev 0x01 reg 0x0002 (dev1 reg2 PHY_ID1 expect 0x3590) rc=0 val=0x3590 (cmd_addr=0x03c11000 cmd_rd=0x0fc13590)
XFI-PROBE 6) phy 0x1e dev 0x01 reg 0x0003 (dev1 reg3 PHY_ID2 expect 0x5085) rc=0 val=0x5085 (cmd_addr=0x03c13590 cmd_rd=0x0fc15085)
XFI-PROBE 6) phy 0x1e dev 0x01 reg 0x0000 (dev1 reg0 control) rc=0 val=0x8000 (cmd_addr=0x03c15085 cmd_rd=0x0fc18000)
XFI-PROBE 6) phy 0x1e dev 0x1e reg 0x400d (dev30 0x400d status link/speed) rc=0 val=0x0000 (cmd_addr=0x03de8000 cmd_rd=0x0fde0000)
XFI-PROBE 6) phy 0x1e dev 0x1e reg 0x4037 (dev30 0x4037 cmd if status) rc=0 val=0x0000 (cmd_addr=0x03de0000 cmd_rd=0x0fde0000)
XFI-PROBE 6) phy 0x1e dev 0x1e reg 0x400e (dev30 0x400e change strap) rc=0 val=0x0000 (cmd_addr=0x03de0000 cmd_rd=0x0fde0000)
XFI-PROBE 6) phy 0x1e dev 0x1e reg 0x4005 (dev30 0x4005 cmd code) rc=0 val=0x8009 (cmd_addr=0x03de0000 cmd_rd=0x0fde8009)
XFI-PROBE 6) lport_mdio after: cfg@+0x5404=0x000020c1 cmd@+0x5400=0x0fde8009
```
- **PHY ID = `0x3590:0x5085` = BCM54991L B0** ✓（与 recon 期望一致；C45 事务本身成功，`cfg` 恢复原值 `0x20c1`）。
- `dev 0x1e 0x400d = 0x0000`：按 `port/drivers/phys/phy_drv_ext3.c:865-926`，bit5 link=0、mode(bits4:2)=0（10M）、`&0xc000 != 0x4000`（`:1346/:1963` 固件 CRC/已载 vote 不通过）。
- `0x4037 = 0x0000`（cmd 接口状态无握手/无固件运行迹象）；`0x400e = 0x0000`；`0x4005 = 0x8009`（命令码寄存器，正是 CFE 最后一次失败命令 `0x8009`；之前 `0x8014` 也失败，见串口）。
- **结论：54991L 上电、C45 可访问，但 Blackfin 固件未加载/未运行，PHY 不 link**（要自己上传固件 → 路线 A）。

### 3.7 其它清单项（§5 要求的记录）
- `lsmod`：`xrdp_m3_probe 950272 0`、`bcm_lport_phys`、`dhd`、`bcm_support_probe`、`bdmf_probe`、`nft_*` 等；无 `bcm_enet`。完整见 `board-p184-probe-session.log`。
- `/proc/kallsyms | grep -E 'lport_mdio45|lport_serdes|lport_init|lport_mdio22'`：
  ```
  T lport_mdio45_rd  [bcm_lport_phys]   T lport_mdio45_wr [bcm_lport_phys]
  T lport_mdio22_rd  [bcm_lport_phys]   T lport_mdio22_wr [bcm_lport_phys]
  t lport_serdes_init / t lport_serdes_reg_read / t lport_serdes_set_txfir / t lport_serdes_speed_set /
  t lport_serdes_lane_of_port / t lport_serdes_get_status / ... (均为 t，未导出)
  t lport_init_driver [bcm_lport_phys]
  ```
  → `lport_mdio45_rd/wr` 可用导出；`lport_serdes_init`/`lport_init_driver` 未导出（完整 bring-up 仍需源码，路线 A 的依据）。
- `ip link`：仅 `lo`、`wl0`、`wl1`、`wl2`（无 m3lan1；stage4 预期）。
- `dmesg | grep -E 'EGPHY|lport|PHY|EXT3|54991|m3lan|Link|xfi|XFI'`：只有本次 XFI-PROBE 行（内核 dmesg 无 CFE 的 EGPHY/54991 行）。
- 串口完整采集（`board-p184-probe-session.log`）含 `lsmod`、`grep kallsyms`、`ip link`、`dmesg grep` 全部原文。

---

## 4. CFE 启动串口关键行（`board-p184.log:455-520`）

```
XRDP INIT start
XRDP INIT FPM Address 000000003e000000
*** FIXME: RDP virtual memory workaround ***
data_path_init_basic: Restore HW configuration
Sleep 200...
access_log_restore: 11745 entries processed
data_path_init_basic: Restore HW configuration done. rc=0
XRDP INIT Done
MAC and PHY Init Start / MDIO! / MSBUS! / SERDES! / XLMAC! / QEGPHY! / RGMII! / LED!
Detecting BCM848xx PHYs...               (全部 N/A，含 8486x/8488x/8488xE...)
Loading firmware into detected phys...
Timed out waiting for command complete
Failed to execute cmd code: 0x8014
Timed out waiting for command complete
Failed to execute cmd code: 0x8009
internal_open: Done
Creating CPU ring for queue number 16 ... 512 packets ...
Creating CPU ring for queue number 0 ... 1024 packets ...
CPU ring init Done
No active ports
CFE> Port 1: EGPHY:GMII:0x2 - Link Up 1000 Mbps Full duplex
Setting as Active
BGW rescue DHCP server ready on 192.168.1.254 (pool .100-.199)
CFE> cpu_tx_ring_init: TX ring initialized. PD ring at 0000000082241380
set_port 1
```
- **现场核对**：CFE 只识别/启动了 Port 1（LAN4，接 Windows 有线口，1 Gbps full），没有任何 Port 4 / XFI / 54991L 的 link 行；`Detecting BCM848xx` 里未见 54991L（p65 enet 成功时见 `board-p65.log:1055` `54991L B0 3590:5085`），随后 EXT3 固件上传超时（`0x8014`/`0x8009`，与当前 `0x4005=0x8009` 一致）。`Restore HW configuration` 的 11745 条恢复未使 BBH_TX4/RX4 生效（§3.3/3.4 实读）。
- 参考对照（p65 成功加载 EXT3 的记录，`port/owrt-test/logs/board-p65.log`）：`:1055` 识别 `54991L B0 3590:5085`、`:1101` 加载固件 294720 B、`:1275-1279` `EXT3-CMD: code=0x8017/0x8001/0x802e/0x8008/0x8009 status=0x0004 polls=0 -> PASS`。

---

## 5. 判读与建议（供 lead 决策）

| 环节 | p184 实测 | 判读 |
|---|---|---|
| LPORT mux 0x210 | 0x210 ✓ | CFE 已配 |
| XLMAC4 | CTRL=0x5003, MODE=0x40(10G), RX_MAX=1518 | CFE 已按 XFI 配 MAC |
| SerDes (Merlin core0/lane1) | 未直接探测（无导出 API，C 阶段未写） | 未知；需 A 阶段 `lport_serdes_init` 做 |
| 54991L C45 身份 | 0x3590:0x5085 ✓ | PHY 在位、MDIO 通 |
| 54991L 固件/链路 | 0x400d=0、0x4005=0x8009、CFE 上传超时 | **固件未运行、无 link → 路线 A** |
| BBH_TX4 / BBH_RX4 | 未初始化（RNRCFG=0、PDBASE=0x80000、PDSIZE=0x70007、DDRTM=0、BBH_RX pkten=0） | 需 **B 的 data_path 初始化**（CFE 恢复表未覆盖 inst4） |
| DS schedq / flow 295 / QM q160 | schedq[0..6] CFE 默认；flow 295 raw=0x9a12（需重写为 0x2000）；QM 读=0xdeadbeaf | 需 B 阶段按 port4 重配并用写后读回验证 |

**建议路线**：先做 **A 的最小集（PHY/SerDes bring-up）**：在 M8 xrdp 树内并入 `lport_drv.c/serdes_access.c/merlin_direct_access.c/lport_mdio.c` 的所需部分 + `phy_drv_ext3.c`/`bcm54991_b0_firmware.h`，以 port4 为对象跑 `mux(已好)→serdes(core0 lane1)→C45→EXT3 固件上传（Blackfin B0）→关 EEE→link`；验证到 `0x400d` link/speed 起来后，再做 **B**（BBH_TX4/RX4/RNR/DS/QM/flow295 配置 + `port@4`/netdev/board.d）。若希望更早点亮 link，可先单独拿 A 的固件上传部分做验证（不必等 netdev）。
- C 阶段自身不能通的原因是硬性的：**PHY 无 link 且 CFE 未配 port4 数据面**。
- 遗留可选项（未做，非 C 要求）：用导出的 `lport_mdio45_rd(30, devad, reg)` 复核本次自写 C45 读值（当前值已与期望 ID 一致，可信）；补读 XLMAC4 其余细分寄存器和 `LPORT` MIB；加 DTS/再冷启。

---

## 6. 限制、风险与未决

1. **QM/DQM 读 0xdeadbeaf**：本 load（stage4、只读、未跑 data_path_init）下 QM 区 AG/raw 读均返回 sentinel，没能验证 q160 是否被占；需在 B 阶段做 `data_path_init` 后复查（或对比 CFE `access_log_restore` 的 11745 条中 q160/flow295 相关项）。
2. **`def_flow` 295 两套解码不一致**（`raw=0x9a12 → vport2/dest0/exc1/cntr154` vs `rx_flow[295] dest=1 vport=31 cntr=255`）：前者是 `RX_FLOW_TABLE[295]` raw 位置读出，后者走驱动另外的 getter（可能是 table 选择/bit 偏移不同）；B 阶段写 `RX_FLOW[295]=0x2000` 前先读回并按 M9 布局核对位域（M9 实测 `RX_FLOW[295]=0x4800`(vport9) / 期望 `0x2000`(vport4)）。
3. **探针里 schedq 字段解码有 bug**（打印 `prefetch/enable` 恒 0，但 raw 明显有值）：仅影响 XFI-PROBE 的文字解码，不影响 raw 字节；B 阶段修库式解码或直接用 raw。
4. **C45 读是“被控探测”**：写 LPORT `+0x5400` CMD（两相事务）、读 `+0x5408` data，结束恢复 `cfg` 原值（`0x20c1`）；未写 PHY 任何配置寄存器，未写 LPORT_CNTRL/serdes/BBH/QM；运行前后 PHY 行为不变。`0x4005` 的写入副作用未做（只读）。
5. **`lport_ports` 默认 0x1 的 C22 崩溃陷阱**：只读探针必须传 `lport_ports=0`；建议 B/A 阶段把 `diag_phy_scan` 的 CSP/remap 门控补上（本轮未改，避免收窄范围）。
6. **只做了 1 次成功冷启**（另 1 次崩溃属操作参数问题，非硬件/镜像问题）；未验证网线在 USB 5G NIC 侧的链路状态（Windows 侧 usb 5G NIC 是否 up 由用户/宿主侧确认；即使对端 up，54991L 无固件也不会有 C45 link）。
7. 本次未改 M9 树与 git 跟踪的提交（M8 树内 `port/xrdp/xrdp_m3_probe_main.c` / `xrdp_m3_probe.ko` 有工作区改动未 commit；lead 可按需提交）。

---

## 7. 证据文件清单

| 文件 | 说明 |
|---|---|
| `port/owrt-test/k618p184.elf` / `.dtb` | p184 镜像（见 §1 hash） |
| `port/owrt-test/p184_build.sh` | 复现构建脚本 |
| `port/owrt-test/logs/board-p184.log` | 冷启 #2 的串口/CFE 日志（`p125_boot` 捕获） |
| `port/owrt-test/logs/board-p184-crash1-serial.log`、`-boot.log`、`p184-crash1-console.txt` | 冷启 #1 崩溃全套 |
| `port/owrt-test/logs/board-p184-dmesg-console.txt` | 冷启 #2 `dmesg` 全量（XFI-PROBE + READ-ONLY DIAG） |
| `port/owrt-test/logs/board-p184-probe-session.log` | 冷启 #2 串口会话（insmod、lsmod、kallsyms、ip link、dmesg grep） |
| `port/owrt-test/logs/board-p184-boot.py`、`board-p184-sh.py` | 冷启与串口采集脚本 |
| `port/xrdp/xrdp_m3_probe_main.c`（工作区） | `xfi_probe` 参数与 `xrdp_m3_xfi_probe()` |

复现步骤：`hap.py off` → 等 12 s → `python3 port/owrt-test/logs/board-p184-boot.py`（需先部署 p184 ELF/DTB 到 TFTP）→ 串口：`dmesg -c; insmod bcm_lport_phys.ko; insmod /lib/modules/6.18.69/xrdp_m3_probe.ko stage=4 xfi_probe=1 lport_ports=0; dmesg | grep -E 'XFI-PROBE|def_flow|rx_flow|QM q'`。
