# M8 SFP-3 P2（p200）：SFP AE10 RX=0 根因对照、补齐与诊断

范围：BGW320-505（BCM96858，6858B0，Linux 6.18.69 移植）的 SFP+ cage AE10（XEPON）PON
数据面。p199 已打通链路/EPN/LIF/fiber data_path/m3sfp0 但板测 `m3sfp0 rx_packets=0`；
p200 只做**离线代码、构建与文档**（不上板、不碰 HA、不写 eMMC、不 rmmod AE）。

参考：
- 4.1.45 SDK：`/home/enthlinn/bgw-cfe/work/sdk-build-41`（`EponMac.c`、`Lif.c`、`Xif.c`、
  `AeDriver.c`、`PonManager.c`、`driver/BCM6858B0/ru_gen/EPON_EPON_AG.h`）
- 4.19 证据：`/home/enthlinn/bgw-cfe/work/ae19/LIF-PATCH.md`（AE10 下 LIF 块不响应写、读全 0，
  数据面走 XIF/EPON MAC；`eth5` RX 正常）
- p198/p199：`docs/plans/M8-sfp-sfp2-code.md`、`M8-sfp-sfp2d-results.md`、
  `M8-sfp-sfp3-p199-code.md`、`M8-sfp-sfp3-p199-results.md`

---

## 1. 对照结论：4.1.45 成功路径 vs p199 实际写入

### 1.1 EPN（`EponEpnInit`，EponMac.c:2000-2128）

p199 关键 dmesg：`ctl0=0x60001173`、`usfec=0x000001`（读的是 0x50 FB 寄存器）、
`max_frame=10000`。逐项对照：

| 项 | 4.1.45（AE10，`EPON_MAC_AE_MODE`） | p199 | p200 处理 |
|---|---|---|---|
| `EPN_CONTROL_0` (0x1000+0x00) 值 | `cfgreplaceupfcs=1(30)`、`cfgappendupfcs=1(29)`、`rptselect=1(8)`、`utxloopback=1(6)`、`utxen=1(5)`、`utxrst_pre_n=1(4)`、`drxen=1(1)`、`drxrst_pre_n=1(0)`，**bit12 `prvdropunmapppedllid=0`**（`EponEpnInit` 在 AE 模式调用 `EponDropUnmapLink(FALSE)`，EponMac.c:2120-2124）→ `0x60000173` | `0x60001173`（**bit12=1**，沿用非 AE 的"drop unmapped LLID"） | `fix bit1`：写 `0x60000173` |
| `EPN_SPARE_CTL` (0x16c4) | 6858B0：`cfgepnspare`(bits2..31) 保留、`ecoutxsnf`(bit1)=1、`ecojira758`(bit0)=0（AE 分支，EponMac.c:2080-2094） | 写 `0x1`（= `ecojira758=1`，非 AE 语义） | `fix bit1`：RMW 保留 spare，清低 2 位后置 `0x2` |
| `EPN_ENABLE_UPSTREAM_FEC` (0x54) | EponSetFecTx 写 `0x54` | **错写 0x50 `ENABLE_UPSTREAM_FB`（只读反馈）**，日志 `usfec=1` 是 FB 回读 | `fix bit1`：写真实 `0x54`=0（AE 默认 FEC off），`0x50` 仅诊断读 |
| `EPN_REPORT_BYTE_LENGTH` (0x58) | EponEpnInit 在 AE 分支写 `0x54` | 未写 | `fix bit1`：`0x58=0x54` |
| `EPN_MINIMUM_GRANT_SETUP` (0x24) | AE 分支写 `0x64` | 未写 | `fix bit1`：`0x24=0x64` |
| `EPN_PERSISTENT_REPORT_CFG` (0x6f4) | AE 分支 RMW：`cfgpersrptduration` 保留，`cfgpersrptticksize=0` | 写 `0xffffffff`（duration/ticksize 全 1） | `fix bit1`：RMW `&=0xffff0000` |
| `EPN_MAIN_INT_MASK` (0xe0) | AE 分支清 bit4 `upinvldgntlenmask` | 未清 | `fix bit1`：RMW `&=~BIT(4)` |
| `EPN_RESET_L1_ACCUMULATOR` (0x2c) / `RESET_L2_RPT_FIFO` (0x48) | EponEpnInit 先置全 1；`PonMgrStartLinks→PonMgrEnableL1L2` 按 link 清零（PonManager.c:679-690） | 只写 `0xffffffff` 从不释放 | `fix bit2`：先置全 1 再写 0 释放（link0 生效，其余 link 空闲） |
| `EPN_ONU_MAC_ADDR` link0 (0x8014131c/0x80141320) | `PonMgrInit` 对 `TkOnuNumTxLlids` 调 `EponSetMac(link,&baseEponMac)`；6858B0 LO = `[31:24]=b2, [23:0]=b3b4b5`，HI = `b0b1` | 未写 | `fix bit3`：写与 `m3sfp0` 相同的 MAC：LO=`(m2<<24)|(m3<<16)|(m4<<8)|m5`，HI=`(m0<<8)|m1` |
| `EPN_ENABLE_UPSTREAM` (0x4c) | `epon_ae_enable` → `EponUpstreamEnable(1<<0)`（AeDriver.c:180） | 写 `1` | 保持写 `1`（所有 mask 下都写） |
| `EPN_DROP_DISC_GATES` (0xc) / `PASS_GATES` (0x14) / `ENABLE_GRANTS` (0x8) | EponEpnInit 后 `EponGrantDisable(EponAllL1Qs)`，enable_grants 全 0 | `0xffffffff / 0 / 0` | 保持 |
| `EPN_CONTROL_1` (0x4) | `clronrd=1`、`disablediscscale=1`、`cfgstalegntchk=1` = `0x00040006` | `0x00040006` | 保持 |
| `EPN_MAX_GNT_SIZE`/`MAX_FRAME_SIZE` (0xe4/0xe8) | `EpnMaxGrantSize` / maxFrameSize（10G 10000） | `20000 / 10000` | 保持 |

### 1.2 XIF / XPCSRX（`XifInit`/`XifInitXpcsRx`/`XifCreateLink`，Xif.c）

| 项 | 4.1.45 | p199 | p200 处理 |
|---|---|---|---|
| `XIF_LLID[0]` (0x2800+0xc0) | `XifCreateLink(0,0x5555)` 写 `0x5555 \| XifLlidEn(bit16)` = **`0x00015555`**；`XifEnableLink(0)` 再 OR bit16 | **从未写**（sfp_ae 只做 XifInit 的 XIF_CTL/XIF_MAC_MODE/XIF_SEC_CTL，未做 CreateLink/EnableLink） | `fix bit0`：写 `0x00015555` |
| `XIF_CTL` (0x2800) | ready+rxn/tx reset release、sec/pmc 复位释放、encrc8chk、p2p；p198 sfp_ae 写 `0x240f3` | 已写 | 不改（`sfp_ae` 保持） |
| `XIF_MAC_MODE` (0x2954) / `XIF_SEC_CTL` (0x295c) | MAC mode 1（AE10）/ sec = `0x3\|0x1` | 已写 | 不改 |
| `XPCSRX` framer (0x300c) / FEC (0x3010) | `cfgxpcsrxfrmren=1(bit2)`、`ebdvlden=1(bit7)`、`rspulken=1(bit4)` → `0x94`；FEC bypass(bit2)=1、failblksh0(bit4)=1 → `0x14`；`xpcsrx_rx_rst=1`、XPCSRX reset 释放 | p198 `sfp_ae` 已做；`CWLOCK=1` | 不改；EponTop reset 时序只动 EPN/LIF/NCO 位，**保持 `sfp_ae` 的 XIF/XPCSRX/XPCSTX reset 位** |
| `XPCSRX RX_STATUS` (0x3048) | bit5 CWLOCK | 1（仅证明 SerDes/PCS lock，不证明 XIF LLID/EPN 放行） | 诊断读 |

### 1.3 LIF（`LifInit`，Lif.c:919-986）

**重要事实（4.19 实测，LIF-PATCH.md §5）**：AE10 模式下 LIF 块不响应写（`/dev/mem`
直写 `0x80141800` 回读仍 0），4.19 成功数据面 `LIF PON_CONTROL=0` 且 `eth5` RX 计数在涨，
数据面走 **XIF/EPON MAC**。因此 LIF 不是 p199 RX=0 根因，p200 的 LIF 补写只求与 4.1.45
一致、便于二分，不作为判据。

| 项 | 4.1.45 LifInit/ae_enable_link | p199 | p200 |
|---|---|---|---|
| reset 时序 | `EponTopClearReset(LifR,FALSE)`→20ms→`TRUE`→20ms | 写 EPON_TOP.RESET 位 | 保持：置 EPN/NCO/LIF（保留其他位）→20ms→释放 LIF→20ms |
| `LIF_PON_CONTROL` (0x1800) | `cfgrxdatabitflip(20)=1`、`cfppsclkrbc(12)=1`、`cfp2pmode(8)=1`、`cfp2pshortpre(7)=1`、`liftxrstn_pre(3)=1`、`liftxen(1)=1`；`LifRxEnable` 另加 `lifrxrstn_pre(2)=1`、`lifrxen(0)=1` | AE10 值 `0x0010118a`（无 rxen） | 保持 `0x0010118a`（10G 路径由 XIF/EPN 放行；rxen 位在 LIF 无效块） |
| `LIF_PON_INTER_OP_CONTROL` (0x1804) | `cfgllidpromiscuousmode(25)=1`、`cftxpipedelay(2)=2`、`cftxipgcnt(2)=2` | `0x02000206` | 保持 |
| `LIF_FEC_CONTROL` (0x1808) | `cffecrxenable/ctx/perllid` = 7 | 7 | 保持 |
| `LIF_SEC_CONTROL` (0x180c) | `secuprstn_pre(3)`、`secdnrstn_pre(2)`；`dismpcpcrypt(31)`/`disoamcrypt(30)` | `0xc000000c`（RMW 保留） | 保持 |
| `LIF_LLID[0]` (0x1840) | `LifCreateLink(0,0x5555)` = `0x15555` | `0x15555` | 保持 |
| `LIF_SEC_UP_MPCP_OFFSET` | **0xf4**（Lif.c:561 `ag_drv_lif_sec_up_mpcp_offset_set`） | **错写 0xb4**（0xb4 实际是 `LIF_LLID` slot 29） | `fix bit4`：写 `0xf4=36`；mask=0 时保留 0xb4 供回退对比 |
| `LIF_INT_STATUS` (0x1814) | 写全 1 清 | `0x003fffff` | 保持 |
| `LIF_LASER_*` (0xd4/0xd8) | 由 `LifSetIdleTime`（PonManager 调用，非 LifInit）设置 | 写 32 / `(32<<16)\|(32\|0x80)` | 保持（AE 激光由 sfp_ae GPIO 控制） |

### 1.4 BBH_RX[8] / dispatcher / data_path_init_fiber

6.18 侧（`vendor/.../data_path_init.c`，p199 已走通 `rc=0`）：
- `bbh_rx_pon_init`：`mac_mode_set(PON,1,1)`（PON 10G/EPON）；`bbh_rx_cfg` 写
  `normal_viq=8`、`excl_viq=17`、`exc_en=1`、`disp_bb=BB_ID_DISPATCHER_REORDER`、
  `sbpm_bb=BB_ID_SBPM`、min_pkt `[0]=64 [1]=16`、max=MTU、`sop_offset=18`、
  `per_flow_th=255`、`crc_omit_dis=0`；随后写 pattern（EPON：data LSB `0x88080000`、
  mask LSB `0xfffe0000`、offset=1）并 `pattern_en=1`、`enable(pkten=1,sbpmen=1)`。
  pattern 用于把 MPCP 控制帧分类到 excl VIQ，不是丢包过滤器。
- `data_path_init_fiber(XEPON)` 之后没有别处覆盖 BBH_RX[8] 配置；p199 之后 `exc_en`
  被置 0（normal VIQ8/group0/core4）。
- p199 的 `diag_dump`/`diag_all` 只扫 BBH 0..7、未读 BBH_RX[8]，所以板测"无 PON BBH_RX
  计数"是诊断覆盖缺口，不等于计数为 0。

**p200 必须补的诊断**：BBH_RX[8]（`BBH_RX_ADDRS[BBH_ID_PON]`，virt 基址见启动日志
`remap` 行；物理 0x80172000 经 WANBBH 窗口重映射）的 enable/macmode/pattern/viq/excl +
PM 计数器（`drv_bbh_rx_get_stat` + 原始寄存器回读），dispatcher VIQ8/17，LIF/EPN/XIF/XPCS。

---

## 2. RX=0 根因假设（按可能性排序）

1. **XIF LLID[0] 未使能**（最可能）：p199 没有写 `XIF_LLID[0]=0x15555`。4.1.45 的
   `ae_enable_link→XifCreateLink(0,0x5555)→XifEnableLink(0)` 才会打开 XIF LLID 表项；
   没有它，XIF 不把下行帧认作 link0。
2. **EPN_CONTROL_0 bit12 `prvdropunmapppedllid=1`**：p199 写了 `0x60001173`，与 4.1.45
   AE 模式显式 `EponDropUnmapLink(FALSE)`（`0x60000173`）相反；在 LLID 未映射时整条下行
   被 EPN 丢弃，和 1 叠加会直接导致 0 帧。
3. **EPN 其余 AE 配置缺失/错误**（`SPARE_CTL=0x1` 非 AE、US-FEC 写到 FB 0x50、缺
   `0x58/0x24`、`PERSISTENT_REPORT_CFG=0xffffffff`、`MAIN_INT_MASK bit4`、L1/L2 reset 未释放）。
4. **ONU MAC 未设置**：`EPN_ONU_MAC_ADDR` link0 全 0。Windows if27 发的是 ARP/ UDP
   广播（DA=ff:ff），可绕过 DA 过滤，所以不是广播丢包主因，但普通单播/回包/CPU 注入
   需要正确 MAC。
5. **LIF 配置**（mpcp offset 0xb4→0xf4 等）：AE10 下 LIF 无效（§1.3），列为次要；
   且 p199 的 `PON_CONTROL` 未开 rxen，p200 保留不改（若后续证明 6858 AE10 需要 LIF RX
   位，再用 mask 增加 bit 试验）。

---

## 3. p200 改动（代码 + 寄存器）

改动文件与行号（当前工作树）：

### 3.1 `port/xrdp/xrdp_m3_sfp_dp.c`

- 新增模块参数：`sfp_fix_mask=0x3f`（107-109）、`sfp_dp_diag=0`（110-112）。
- 新增 EPON 映射与寄存器定义：EPON 窗口 `0x80140000/0x4000`（124-136）；
  EPN（143-183，含 `ENABLE_US_FEC=0x54`、`REPORT_BYTE_LEN=0x58`、
  `MIN_GRANT_SETUP=0x24`、`SPARE_CTL=0x6c4`、`PERSISTENT_REPORT_CFG=0x6f4`、
  `ONU_MAC_LO=0x131c/HI=0x1320`）；LIF（185-221，`SEC_UP_MPCP_OFF=0xf4`）；XIF
  （223-235，`LLID0=0xc0`）；XPCSRX/XPCSTX（237-255）；BBH_RX raw offset（257-270）。
- `sfp_dp_mac_init()`（277-285）：`get_random_bytes` 生成 `02:xx` 本地管理 MAC（netdev
  与 ONU MAC 共用），`sfp_dp_epon_map()`（287-293）`ioremap(0x80140000,0x4000)`。
- `sfp_dp_epn_lif_up()`（382-528）：
  - reset：`old |= EPN|NCO; clear LIF; write; msleep(20); set LIF; write; msleep(20)`，
    保留 XIF/XPCSRX/XPCSTX 位（最终 `0x71→0x77`）。
  - `fix bit1`：CTL0=`0x60000173`；`SPARE_CTL` RMW `|0x2`；`0x54=0`；`0x58=0x54`；
    `0x24=0x64`；`PERSISTENT_REPORT_CFG &= 0xffff0000`；`MAIN_INT_MASK &= ~BIT(4)`。
  - `fix bit2`：`RESET_L2_RPT_FIFO`/`RESET_L1_ACCUM` 先 `0xffffffff` 再 `0`。
  - `fix bit3`：写 `ONU_MAC_LO/HI`（`[m2,m3,m4,m5]` / `[m0,m1]`，格式经
    `EponSetMac` 与 6858B0 字段 `mfgAddrRegLo[31:24]`、`onuaddrreg[23:0]`、
    `mfgAddrRegHi[15:0]` 验证）。
  - `fix bit0`：`XIF_LLID[0] = 0x00015555`。
  - `fix bit4`：`LIF_SEC_UP_MPCP_OFFSET` 0xf4（mask=0 时 0xb4）。
  - 最后 `EPN_ENABLE_UPSTREAM=1`；新增 7 行 readback dmesg（EPN/LIF/XIF/ONU MAC/int）。
- `xrdp_m3_sfp_dp_diag()`（711-907，只读、受 `sfp_dp`/`sfp_bbh_ready` 保护）：
  - LIF：PON_CONTROL/IOP/FEC/SEC/INT/LLID0/SEC_UP_MPCP + RX 计数
    `AGG_GOOD_FRM(0x104)`、`AGG_MPCP_FRM(0x100)`、`AGG_ERR_FRM(0x144)`、
    `UNDERSZ(0x10c)`、`OVERSZ(0x110)`、`CRC8(0x114)`、`LINE_CODE_ERR(0xfc)`；
  - EPN：CTL0/CTL1/ENABLE_UPSTREAM/0x50/0x54/SPARE/RPTLEN/MINGNT/L1RST/L2RST/INT_ST/INT_MASK
    + ONU_MAC LO/HI；
  - XIF：CTL/LLID0/MAC_MODE/SEC_CTL + `PMC_RX_CNT(0x78)`、`XPN_DATA_FRM_CNT(0x8c)`、
    `XPN_MPCP_FRM_CNT(0x94)`、`XPN_OAM_FRM_CNT(0x98)`、`XPN_OVERSIZE_FRM_CNT(0xa0)`、
    `SEC_ABORT_FRM_CNT(0xa4)`；
  - XPCSRX：INT_STAT(0x04)/FRAMER_CTL(0x0c)/FEC_CTL(0x10)/STATUS(0x48，CWLOCK bit5、CWLOSS
    bit6)/FRAMER_STATE(0x5c)/MISBRST_CNT(0x64)/FEC_NQUE(0x78/0x7c)/FEC_CW_FAIL/TOT(0x90/0x94)/
    FEC_CORRECT(0x98/0x9c)/IDLE_GOOD/ERR_PKT(0xe0/0xe4)；XPCSTX CTL/MAC_MODE；
  - BBH_RX[8]：`drv_bbh_rx_configuration_get`（normal/excl VIQ、disp/sbpm BB、sop、flowth、
    crc_omit、excl_cfg、min/max pkt）、AG getter（enable/mac_mode/pattern_en/exc_en）、
    pattern data/mask/offset、`drv_bbh_rx_get_stat` PM/error 计数、raw 回读
    `BBH_RX_ADDRS[8]+{0x0,0x4,0x8,0xc,0x10,0x14,0x18,0x3c,0x60,0x100,0x11c,0x124,0x12c}`；
  - dispatcher：`vq_en`、VIQ8/17 的 credit/q_dest/crdt_cfg。
- netdev（650-665）：MAC 改为 `sfp_dp_mac_init()`+`eth_hw_addr_set(dev, sfp_dp_mac)`，
  并置 `dev->addr_assign_type = NET_ADDR_RANDOM`。
- `xrdp_m3_sfp_dp_init()`（910-997）：`WRITE_ONCE(sfp_bbh_ready,false)`、预生成 MAC、
  p200 启动日志（`fix_mask/rx_path/diag`）；`data_path_init_fiber rc==0` 后置
  `sfp_bbh_ready=true`；结尾若 `sfp_dp_diag=1` 打一次 `sfp_diag[init]`；
  `exit` 清 `sfp_bbh_ready`。

### 3.2 `port/xrdp/xrdp_m3_sfp_dp.h`

- 20-25：`extern int sfp_fix_mask, sfp_dp_diag;`、`void xrdp_m3_sfp_dp_diag(const char *tag);`。

### 3.3 `port/xrdp/xrdp_m3_probe_main.c`

- 8065：`xrdp_m3_diag_all()` 末尾调用 `xrdp_m3_sfp_dp_diag(tag)`。
- 10483：`xrdp_m3_live_dump()`（`echo 1 > /sys/module/xrdp_m3_probe/parameters/diag_dump`
  触发）末尾调用 `xrdp_m3_sfp_dp_diag(tag)`。

### 3.4 默认零副作用

- `sfp_dp=0`（p200off / 默认）时 `xrdp_m3_sfp_dp_init` 立即返回，diag 立即返回；
  不 ioremap、不写 EPON/EPN/LIF/XIF、不改 BBH/dispatcher；p198-off 等价。

---

## 4. p200 诊断读法

- 冷启：overlay 里 `sfp_dp_diag=1`，在 `init done` 后输出一组
  `xrdp_m3: sfp_diag[init] ...`（每次启动固定 ~11 行，**不刷屏**）。
- 运行期任意时刻（if27 发帧后）：
  ```sh
  echo 1 > /sys/module/xrdp_m3_probe/parameters/diag_dump
  dmesg | grep -E 'sfp_diag\[diag_dump\]|xrdp_m3: live\[diag_dump\]' | tail -20
  ```
  `diag_dump` 同时跑 `xrdp_m3_live_dump()` 与 `p138_dump()`，其中新增 `sfp_diag[diag_dump]`。
- 也可整轮 `diag=1`（stage3/4/5 的 `diag_all` 会带 `sfp_diag[stage3/4/5]`）。
- 注意：AE10 下 LIF 块回读全 0 属于已知现象（4.19 证据），**不能拿 LIF=0 判失败**；
  真正判据是 XIF/EPN/XPCSRX/BBH_RX/IP 的计数与 `m3sfp0 rx_packets`。
- `xrdp_m3_diag_all` 只读 BBH 0..7 的旧代码未改；PON 数据在 BBH_RX[8]（WANBBH 窗口）。

---

## 5. 构建产物

构建：
```sh
KDIR=/home/enthlinn/BGW320/immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69
CROSS=/home/enthlinn/BGW320/immortalwrt/staging_dir/toolchain-aarch64_cortex-a53_gcc-15.3.0_musl/bin/aarch64-openwrt-linux-musl-
STAGING_DIR=/home/enthlinn/BGW320/immortalwrt/staging_dir/target-aarch64_cortex-a53_musl
make -j8 -C $KDIR M=$PWD/port/xrdp MO=$PWD/port/xrdp/m3-build-p200 XRDP_BUILD_M3=1 ARCH=arm64 CROSS_COMPILE=$CROSS STAGING_DIR=$STAGING_DIR modules
cp port/xrdp/m3-build-p200/xrdp_m3_probe.ko port/xrdp/xrdp_m3_probe.p200.ko
${CROSS}strip --strip-debug port/xrdp/xrdp_m3_probe.p200.ko
python3 port/owrt-test/p200_build.py | tee port/owrt-test/p200-build.txt
```
（注意：`${CROSS}strip` 要带花括号；`$CROSSstrip` 会被 shell 当成变量 `CROSSstrip`。）

| 文件 | 大小 | md5 | sha256 |
|---|---|---|---|
| `port/xrdp/xrdp_m3_probe.p200.ko` | 1,710,424 B | `efe18c0253e36e3db58c0d9825bb244d` | `c57240102bd4c6090ba94d43d5f8a2d4ab43f1ee4d2326164b0a59a8076c5fab` |
| `port/owrt-test/k618p200.elf` | 43,425,800 B | `05cada17aca5f5d1b92d69e4ad627108` | `9b0ba89ed22b80830a356a19d222c9c7af07c597b1bf41b8bc839283ddd96cf9` |
| `port/owrt-test/k618p200.dtb` | 7,661 B | `3e9ecab17c3cfdecfec12f151f0342bc` | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` |
| `port/owrt-test/k618p200off.elf` | 43,425,800 B | `c9037cf131cbf4cf36fc6d8e9a3b56c5` | `849aa28c5eb21c8aa22e1ff44f0b56da2fe3270f248ac2f84ea2f6bfab420731` |
| `port/owrt-test/k618p200off.dtb` | 7,661 B | `3e9ecab17c3cfdecfec12f151f0342bc` | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` |
| `port/owrt-test/k618p200x.elf` | 43,425,800 B | `43e48403df05a94292c5a5199abbfcc9` | `917415ae20b4568c046c029d03592c2b6797dad0bd41eaa39a6e0bcbab7358e2` |
| `port/owrt-test/k618p200x.dtb` | 7,661 B | `3e9ecab17c3cfdecfec12f151f0342bc` | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` |

- 三个 ELF 共用同一 `xrdp_m3_probe.p200.ko`（sha 同上）、`bcm_support_probe.p198.ko`
  （`ff01d109...50db`）、`bcm_lport_phys.p191.ko`（`ab17a5c4...ba4a`）；
  DTB 全部 = `k618p190.dtb`（`910816d4...29c5`）。
- 嵌入 cpio：801 entries（800 real + TRAILER），slack：p200 2,753,540 B、p200off/p200x
  2,754,052 B（容量 28,816,384 padded）。
- 校验：`p200_build.py` 复核 p187–p199 所有旧镜像/sha 未变、base=p190、key overlay 条目
  raw 一致、嵌入 ko/overlay 回读 sha 一致。
- 已复制到 `/mnt/c/tftproot/`（即 `C:\tftproot`）：`k618p200*.elf/.dtb`（sha 与上表一致）。

### overlay 参数行（`etc/modules.d/60-xrdp-m3`）

- **p200**（normal VIQ8）：
  `... diag=0 pon_mode=ae10 pon_laser=1 sfp_dp=1 sfp_dp_mask=0xf sfp_rx_path=0 sfp_tx_path=0 sfp_fix_mask=0x3f sfp_dp_diag=1`
- **p200x**（exclusive VIQ17）：
  `... diag=0 pon_mode=ae10 pon_laser=1 sfp_dp=1 sfp_dp_mask=0xf sfp_rx_path=1 sfp_tx_path=0 sfp_fix_mask=0x3f sfp_dp_diag=1`
- **p200off**（回归）：
  `... diag=0 pon_mode=off pon_laser=0 sfp_dp=0`

参数说明：`sfp_fix_mask` 各位可单独关（`0`=p199 原行为）：bit0 XIF_LLID0；bit1 EPN
CTL0/SPARE/0x54/0x58/0x24/PERSISTENT/INT_MASK；bit2 EPN L1/L2 reset 释放；bit3 ONU MAC；
bit4 LIF mpcp offset 0xf4（bit5 保留）。

---

## 6. 预期 dmesg 与判据（p200 冷启 -> if27 发帧）

### 6.1 冷启关键行（应为）

- `xrdp_m3: sfp_dp: p200 PON data path start mode=ae10 mask=0xf fix_mask=0x3f rx_path=0 tx_path=0 diag=1`
- `sfp_dp: p200 fix=0x3f EPN/LIF up mode=ae10 RESET 0x000071->0x000077`
- `EPN ctl0=0x60000173 ctl1=0x00040006 up=0x00000001 usfec54=0x00000000 fb50=0x00000000
  max_frame=10000 spare=0x00000002 rptlen=0x00000054 mingnt=0x00000064 l1rst=0x00000000
  l2rst=0x00000000 int_mask=0x...`（`ctl0` 关键：bit12=0、bit6/5/4/1/0=1）
- `EPN onu_mac=<lo>/<hi> ... mac=02:xx:xx:xx:xx:xx`（与 `m3sfp0` 地址一致）
- `XIF llid0(rd)=0x00015555 (fix bit0=1)`
- `EPN main_int_status(rd)=...`
- `data_path_init_fiber(MAC_TYPE_XEPON) rc=0`
- `BBH_RX_WAN exc_en=0 (normal VIQ8 group0/core4)`；`flow0 -> vport0 ...`、
  `vport0 cfg ...`、`m3sfp0 registered mac=...`、`init done mode=ae10 mask=0xf ready=1`
- `sfp_diag[init]` 关键判据（数值应为）：
  - `XIF ctl≈0x240f3 llid0=0x15555 mac_mode=1 sec=0x3`
  - `XPCSRX status=... cwlock=1`（CWLOCK 自 `sfp_ae` 起保持 1，CWLOSS=0 更佳）
  - `BBH_RX[8] pkten=1 sbpmen=1 mac=1/gpon=1 pat_en=1 exc_en=0 viq=8/17 disp_bb=6(或实际ID)
    sbpm_bb=... sop=18 flowth=255 crc_omit=0`；`raw ... enable=... macmode=...`
  - `DISP vq_en=0x30ffffff viq8=1/17=1 viq8(credit=... bb=... trgt=0 dest=... rc=0)`
  - LIF 行全 0（AE10 不响应写）属正常。

### 6.2 发帧后（Windows if27 发 24+ 帧，板侧 `ip link set m3sfp0 up`）

判据顺序（由下到上，用来定位断点）：

1. **SerDes/PCS**：XPCSRX `idle_good`/`fec_cor`/`cw_tot` 或 `status.cwlock` 应活跃/增长；
2. **XIF 收到帧**：`XIF xpn_data` 增长（若 `pmc_rx/xpn_data` 恒 0 → XIF_LLID0/EPON_TOP/
   XPCS 层问题，检查 `XIF llid0=0x15555` 与 `XPCSRX int` 错误位）；
3. **EPN 放行**：`EPN main_int_status` 无持续 `upinvldgntlen`，`BBH_RX[8] inpkt` 增长；
   若 XIF 增但 BBH `inpkt` 不增 → EPN drop（查 ctl0 bit12、ONU MAC、EPN 计数/中断）；
4. **BBH_RX[8] 分类**：`inpkt` 增长而 `disp_cong`/`no_sbpm`/`no_sdma`/`crc_err` 不增；
   若 `inpkt` 增而 `fabric` 不进 → dispatcher VIQ8/17 配置/credit（对照 p200 vs p200x）；
5. **CPU 环**：ring0 出现 PON 帧，`m3sfp0 rx_packets` 增长；`rdd_rx_flow` vport0 计数变化；
6. 若 2/3/4 某级为 0，按 §8 二分。

Windows 发帧（在 Windows 10/11 管理端；确认 if27 是 Ethernet 9 的 10Gbps 口）：

```powershell
# 查看接口（接口名可能为 "以太网 9"）
Get-NetAdapter | Where-Object {$_.InterfaceDescription -match 'BCM|Broadcom|Ethernet'} |
  Format-Table Name,InterfaceIndex,Status,LinkSpeed,MacAddress
# 用接口名发 24 个 ARP 广播 + 24 个 UDP 广播（示例）
$if = "以太网 9"
1..24 | ForEach-Object { ping -n 1 -w 100 192.168.1.255 | Out-Null }
# 或 UDP 广播（端口 9）
1..24 | ForEach-Object {
  $c = New-Object System.Net.Sockets.UdpClient
  $c.EnableBroadcast = $true
  $b = [Text.Encoding]::ASCII.GetBytes(("BGW320-P200-" + $_).PadRight(60,'.'))
  $c.Send($b, $b.Length, "192.168.1.255", 9) | Out-Null
  $c.Close()
}
```
（Windows 侧 ARP 表/邻居发现对 `192.168.1.255` 不产生单播，但会发广播帧；若需单播，
可对 `192.168.1.1` 做 `arp -d 192.168.1.1; ping 192.168.1.1`。）

板侧：

```sh
ip link set m3sfp0 up
ip -s link show m3sfp0
dmesg | grep -E 'sfp_dp|m3sfp0|sfp_diag' | tail -40
echo 1 > /sys/module/xrdp_m3_probe/parameters/diag_dump
dmesg | grep 'sfp_diag\[diag_dump\]' | tail -15
cat /proc/net/dev | grep -E 'm3sfp0|eth|wlan'
```

---

## 7. 板测步骤（建议顺序；本任务未上板）

1. **p200off 冷启回归**（可选但推荐）：TFTP 起 `k618p200off.elf` + `k618p200off.dtb`；
   确认 `pon_mode=off`、无 `sfp_dp`/`sfp_ae` 写入、LAN/WiFi 正常、无 `sfp_diag` 输出。
2. **p200 冷启**：TFTP 起 `k618p200.elf` + `k618p200.dtb`（固化流程见 `bgw320-tftp-boot`
   技能；slot 语义注意）。启动后抓完整 dmesg 并存 `port/owrt-test/logs/board-p200.log`。
   核对 §6.1 的 `ctl0=0x60000173`、`XIF llid0=0x15555`、`EPN onu_mac`、`BBH_RX[8]`
   回读、`sfp_diag[init]`。
3. `ip link set m3sfp0 up`（carrier 应为 1；`ethtool`/`ip -s` 记录基线）。
4. Windows if27 发帧（§6.2），立即 `echo 1 > .../diag_dump`，抓 `dmesg`、`ip -s link
   show m3sfp0`、`cat /proc/net/dev`、ring0 diag（`diag_dump` 同轮）并存档
   `port/owrt-test/p200-live-dump.txt`。
5. 若 p200 仍 0：按 §8 用同一 p200 模块 + 修改 overlay 参数（`sfp_fix_mask`/`sfp_rx_path`）
   重新打 elf 做二分（不必重新编译 ko）。
6. 若 p200 通：再测 p200x（`k618p200x.elf`）对比 normal VIQ8 与 exclusive VIQ17 的
   BBH/dispatcher/计数差异，决定后续默认路径；LAN/WiFi 回归与 p199 同项。

---

## 8. 若 0 增长的二分计划

每次只改一个 overlay 参数（同一 `p200` ko），冷启 + if27 发帧 + `diag_dump`，观察
§6.2 六级计数：

1. **p200x（`sfp_rx_path=1`）**：验证 BBH_RX[8] `exc_en=1`/VIQ17/group1/core1；若 p200 的
   `inpkt>0` 但 ring0 无帧而 p200x 通，问题在 normal VIQ8/group0/core4 分发；若 p200x
   的 `inpkt=0`，问题在 BBH 之前（XIF/EPN）。
2. **`sfp_fix_mask` 分组**：
   - `sfp_fix_mask=0x1`（只开 XIF_LLID0，其余保持 p199）：验证 XIF_LLID0 是否是唯一必要修复；
   - `0x2`（只开 EPN CTL0/SPARE/FEC/0x58/0x24/PERSISTENT/INT_MASK）：验证 EPN drop；
   - `0x0`（全 p199 行为）：应与 p199 一样 RX=0，作阴性对照；
   - `0x4`（只释放 L1/L2 reset）、`0x8`（只写 ONU MAC）分别确认次要项。
   （若 `0x1` 或 `0x2` 即通，说明 p200 其余位不必需；若 `0x3` 才通，记录组合。）
3. **`sfp_dp_mask` 分层**：`0xf`→`0x7`（无 netdev）、`0x3`/`0x2`/`0x1`，配合 ring0/diag：
   确认 `data_path_init_fiber` 与 flow/vport 各自影响（p199 已知 `data_path_init_fiber rc=0`）。
4. **BBH_RX[8] 未写配置**：若 `sfp_diag` 显示 `pkten=0`/`viq` 不对/`pattern_en=0` 或
   `data_path_init_fiber` 之后被覆盖，则按 `data_path_init.c` 的 `bbh_rx_pon_init` 顺序补写，
   并保持 `normal_viq=8/excl_viq=17` 与 `sop=18`、min/max 一致；同时核对 `BBH_TX`/QM group1。
5. **EPN 计数/中断**：若 BBH `inpkt` 仍 0 且 XIF 有帧，读 EPN `MAIN_INT_STATUS` 与
   4.1.45 `EponMainInt` 位图定位 drop 原因（`upinvldgntlen`/unmapped LLID/CRC/oversize）；
   必要时在 diag 增加 EPN 计数器（需查 `EPON_EPON_AG.h` 的 EPN 计数寄存器偏移后再补）。
6. **LIF 仍为 0**：与 4.19 证据一致，不作为失败；只有在 XIF→EPN→BBH 全链路已通而仍
   无 CPU 帧时，才考虑 6858B0 AE10 是否需要 LIF RX 位（bit0/bit2）或 `PonMgrRxEnable`
   对应的 XIF framer 重写（`XifRxEnable`，0xc bit2 已由 sfp_ae 置 1）。

---

## 9. 风险与回退

- **XIF_LLID0/EPN 写**仅在 `sfp_dp=1` 且 `pon_mode=ae10` 时发生；`pon_mode=off`/`sfp_dp=0`
  零写入（p200off 可回退验证）。`EPON_TOP.RESET` 仅动 bit0/1/2，`sfp_ae` 写入的
  XIF/XPCSRX/XPCSTX 位保留，最终仍为 `0x77`；`XPCSRX CWLOCK=1`/`SERDES 0x7d` 判据不变
  （p200 未在 EPN/LIF up 中改 XPCS/XIF reset/CTL）。
- **EPN L1/L2 reset 清零**：4.1.45 在 `PonMgrEnableL1L2` 仅清 link0 位，p200 写 0 会清全部
  位；其它 link 未使用，风险低；可用 `sfp_fix_mask=0x3d` 关闭 bit2 回退。
- **ONU MAC**：p200 使用随机本地管理 MAC（`02:`），在每次启动重新生成；p199 的
  `m3sfp0` 也是随机地址。若需固定，可在 overlay/参数新增 `sfp_mac=`（本轮未做）。
- **诊断输出**：冷启固定一次（`sfp_dp_diag=1`，约 11 行）；运行期只在 `diag_dump`/`diag_all`
  时输出；不会定时刷屏。`sfp_bbh_ready=false`（fiber init 失败/未映射）时 BBH 段只打
  一行提示，不访问 BBH 寄存器。
- **回退**：任何异常直接用 p199 镜像（`k618p199.elf/.dtb`）或 p200off；p200 不改
  p198 support/p191 lport/p190 base/dtb；所有旧镜像 sha 已在构建脚本中校验未变。
- **未验证**：p200 未上板，静态构建/寄存器对照通过，板测结果待补。

---

## 10. 复现与文件清单

- 代码：`port/xrdp/xrdp_m3_sfp_dp.c`、`xrdp_m3_sfp_dp.h`、`xrdp_m3_probe_main.c`
- 模块：`port/xrdp/xrdp_m3_probe.p200.ko`（sha `c5724010...5fab`）
- 构建：`port/owrt-test/p200_build.py`、`p200_overlay/`、`p200off_overlay/`、
  `p200x_overlay/`；日志 `port/owrt-test/p200-build.txt`
- 镜像：`port/owrt-test/k618p200{off,x,}.elf/.dtb`（见 §5）；`/mnt/c/tftproot/` 同样
  6 个文件（sha 一致）
- 既有 p199 产物未改（sha 校验通过）。
