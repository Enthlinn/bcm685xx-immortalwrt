# M8 SFP-0：静态六问与最小实现设计（BGW320-505 / BCM6858，6.18 xrdp_m3 栈）

- 日期：2026-12-31
- 性质：只读静态调研 + 设计；未上板、未构建、未改任何源码/配置。本文件为新增。
- 前置：`docs/plans/M8-sfp-recon.md`（验收版，249 行）。本文件回答其 §4.2 的六问，并把 SFP-1..4 的写域、判据、风险落成可执行计划。
- 证据等级：
  - **[实]** = 已在仓库源码/4.19 日志/4.1.45 SDK 中逐行核对（file:line 见文）。
  - **[推]** = 由寄存器/代码静态推导，需板测或进一步静态核对确认。
  - **[待]** = 当前仓库缺源码/日志，必须补静态查证后才能动手。

## 0. 摘要

1. **硬件事实**：顶部光口 = `WAN_TOP`（SerDes/PMI/gear-box，`0x80144000`） + `EPON_TOP`（`0x80144000` 之前的 `0x80140000` 系列：EPN `0x80141000` / LIF `0x80141800` / NCO `0x80142000` / XIF `0x80142800` / XPCSRX `0x80143000` / XPCSTX `0x80143800`） + `BBH_RX/TX_PON`（实例 8，`0x80172000`/`0x80170000`） + XRDP dispatcher / RNR / QM / DMA0/SDMA0。**LIF 无 host 内存 DMA**，所以“独立 netdev 直接操作 LIF”不可行；数据面必须经 XRDP（BBH/RNR/QM）[实]。
2. **路线**：推荐 **C2（手工最小 PON 路径）**，以 6856-pon / `bcm6856_xrdp` PON 段为蓝本（两片 IP 的 EPON_TOP 子块相对偏移完全相同 [实]）：
   - **SFP-2（link）不需要完整 PON 数据面**：只做 WAN_TOP AE SerDes + `EPON_TOP.RESET/CONTROL` + XPCSRX framer，就能拿到 SerDes RX lock / CWLOCK，并让对端 X520 看到 10G link（4.19 成功态寄存器快照见 §3.4）[实+推]。
   - **SFP-3（RX）**：优先复用 6858 gen-src 已编入 `xrdp_m3_probe.ko` 的 `bbh_rx_pon_init()`（static，同模块内可直接调用）；或先在 xrdp_m3 内按 6856 方式手写 BBH_RX_PON 寄存器 [实]。
   - **SFP-4（TX+netdev）**：优先 6856 式 **FPM token → RNR core1 Q7 直写**（`bcm6856_xrdp_pon_xmit_raw`），避开 `rdd_tm_epon_cfg()` / image3 US TM / OMCI/T-CONT；不先走 C1 的 `data_path_init_fiber()` [推]。
3. **编译现实**：`xrdp_m3_probe.ko` 已定义 `EPON`、未定义 `_CFE_REDUCED_XRDP_`；`data_path_init_fiber`（T）、`data_path_init_gbe`（T）、`rdd_tm_epon_cfg`（T）、`bbh_tx_pon_init`（t）都在符号表里，但 **不在 `__ksymtab`**（未 `EXPORT_SYMBOL`），`bbh_rx_pon_init` 已被内联。因此新逻辑要么编进 `xrdp_m3_probe`，要么给需要的符号加 `EXPORT_SYMBOL` [实]。
4. **M8 启动链现实**：M8 内存启动不加载 `bcm_enet_probe` / `rdpa_gpl_probe`（p180 起删掉 `rdpa_core_probe.ko` 省 4.47 MB），因此 **`wan_serdes_auto_init()` 没人调用、PSP scratchpad 默认值也没人填**（`compat_shims.c` 的 RAM PSP 初始为空）[实]。PON 初始化必须由 xrdp_m3 的模块参数触发（默认关），不能依赖 CFE/nvram（也不应写 eMMC）。
5. **SFP I2C**：6.18 树里没有 6858 的 I2C 驱动（无 `bcm63000-i2c`）、没有 `bcmbca-pinctrl`、也没有 63xx GPIO 驱动；`bcm_support_probe` 已导出 `bcm_gpio_{get,set}_{dir,data}`。SFP-1 走 **GPIO bit-bang 只读 EEPROM 0x50**；引脚对（候选 SCL/SDA=GPIO26/25 或 GPIO23/24）与 pinmux 必须先只读确认，**模块不在位/EEPROM 不可读时绝对禁止任何 AE/SerDes 写** [实+推]。
6. **需要用户确认**：SFP 模块类型/料号（是否 10GBASE-R 光模块或 DAC，不是 PON BOSA）、光纤类型/接头、对端 X520-2（只支持 10G/1G，不支持 2.5G）、是否允许点对点 AE 打激光（不接 OLT）、AE 口 IP 规划（如 192.168.77.1/24 ↔ 192.168.77.2）与角色（独立口/桥接/WAN）。详见 §5。

---

## 1. 问题 1：6858 EPON 基址与寄存器定义（对照 6856-pon）

### 1.1 基址与子块（4.1.45 SDK 与 4.19 实测一致）

4.1.45 4.19 实测推导基址（`/home/enthlinn/bgw-cfe/work/ae19/evidence/patchAB/03-A-lifstat.txt:3`，read-only `/dev/mem`）：
`TOP=0x80140000 LIF=0x80141800 XPCSRX=0x80143000 XPCSTX=0x80143800 MISC=0x80144040 SERDES=0x80144094`。

AG 源（`/home/enthlinn/bgw-cfe/work/sdk-build-41/bcmdrivers/broadcom/char/epon/impl2/driver/BCM6858A0/ru_gen/`，头为 Broadcom DUAL/GPL v2+link exception，2015）[实]：

| 块 | 基址 | AG 文件 | 0x80140000 起偏移 | 6856-pon 相对偏移（`bcm6856_pon_epon.c:49-59`） |
|---|---|---|---|---|
| EPON_TOP | `0x80140000` | `EPON_EPON_TOP_AG.c`、`EPON_EPON_AG.h/.c` | `0x0000` | `EPON_TOP_OFF 0` |
| EPN (ONU MAC) | `0x80141000` | `EPON_EPN_AG.c`、`EPON_EPN_ONU_MAC_ADDR_AG.c`(0x8014131c起)、`EPON_EPN_TX_L1S_SHP_AG.c`(0x80141424起) | `0x1000` | `EPN_OFF 0x1000` |
| LIF | `0x80141800` | `EPON_LIF_AG.c` | `0x1800` | `LIF_OFF 0x1800` |
| NCO | `0x80142000` | `EPON_NCO_ADDR_AG.c` | `0x2000` | `NCO_OFF 0x2000` |
| XIF | `0x80142800` | `EPON_XIF_AG.c` | `0x2800` | `XIF_OFF 0x2800` |
| XPCSRX | `0x80143000` | `EPON_XPCSRX_AG.c` | `0x3000` | `XPCSRX_OFF 0x3000` |
| XPCSTX | `0x80143800` | `EPON_XPCSTX_AG.c` | `0x3800` | `XPCSTX_OFF 0x3800` |
| CLK_PRG_SWCH | `0x80140800` | `EPON_CLK_PRG_SWCH_ADDR_AG.c` | `0x0800` | （6856 无/在上层） |
| WAN_TOP（SerDes/PMI/PMD） | `0x80144000` | 4.1.45 `pon_drv/impl1/wan_top/impl3/ru_gen/WAN_TOP_AG.*` | 独立块 | 6856 `bcm6856_pon_serdes.c` 基址另行 |

结论：**6856-pon 的 `bcm6856_pon_epon.c` 相对偏移可 1:1 映射到 6858**；差别只是 6858 把子块按 `0x800` 页对齐、且 `EPON_TOP` 块位于 `0x80140000`（6856 为 `0x82dac000`）[实]。

### 1.2 6858 寄存器读写面（4.1.45 AG + 4.19 实测）

**EPON_TOP（`0x80140000`）**：
- `+0x00 SCRATCH`；`+0x04 RESET`；`+0x08 INTERRUPT`；`+0x10 CONTROL` [实，`EPON_EPON_AG.h:10-20`]。
- `RESET` 字段（`EPON_EPON_AG.h:43-90`）：bit0 `EPNRST_N`、bit1 `LIFRST_N`、bit2 `NCORST_N`、bit3 `CLKPRGRST_N`、bit4 `XIFRST_N`、bit5 `XPCSTXRST_N`、bit6 `XPCSRXRST_N`（bit7..31 reserved；**不是** 6.18/6856 注释里的“TOD_N”，以 6858 AG 为准）[实]。
  - 4.19 AE_10G 成功态 `RESET=0x71` = bit0+4+5+6 置 1（EPN、XIF、XPCSTX、XPCSRX 出复位；LIF/NCO/CLKPRG 保持复位）[实，`03-A-lifstat.txt:24`]。
- `CONTROL` 字段：bit0 `CTL_10G_DS`、bit1 `CTL_10G_US`、bit2 `CTL_2G_DS` [实，`bcm6856_pon_epon.c:68-70` 对照]；4.19 AE_10G 成功态 `CONTROL=0x3`（10G 双向）；1G AE 应为 `0x0` [推]。

**LIF（`0x80141800`）** 关键偏移（`EPON_EPON_AG.h`）：`+0x00 PON_CONTROL`、`+0x04 PON_INTER_OP_CONTROL`、`+0x08 FEC_CONTROL`、`+0x0c SEC_CONTROL`、`+0x14 INT_STATUS`、`+0x18 INT_MASK`、`+0x1c DATA_PORT_COMMAND`、`+0x20 DATA_PORT_DATA`、`+0x40 LLID`、`+0xc0 TIME_REF_CNT`、`+0xc4 TIMESTAMP_UPD_PER`、`+0xc8 TP_TIME`、`+0xcc MPCP_TIME`、`+0xd0 MAXLEN_CTR`、`+0xd4 LASER_ON_DELTA`、`+0xd8 LASER_OFF_IDLE`、`+0xdc FEC_INIT_IDLE`、`+0xe0 FEC_ERR_ALLOW`、`+0x100..0x124 RX_AGG_*` [实]。
`PON_CONTROL` 位（`bcm6856_pon_epon.c:74-82` 对照）：bit0 RXEN、bit1 TXEN、bit2 RXRSTN_PRE、bit3 TXRSTN_PRE、bit4 LASER_ACTHI、bit5 TXLASERON、bit6 LASEREN、bit10 TX2RX_LPBK、bit12 PPSCLKRBC、bit20 RXBITFLIP。4.19 AE 10G `LIF PON_CONTROL=0x0`（LIF 未启用，仅 TX-only 由 XPCSTX/SerDes 维持对端 link）[实，`15-B-xpcs-int.txt:13`]。

**XIF（`0x80142800`）**：`+0x00 XIF_CTL`，位：bit0 `SECRXRSTN`、bit1 `PMCRXRSTN`、bit2 `DIS_TX_MPCP_ENC`、bit3 `DIS_TX_OAM_ENC`、bit7 `DTPORTRSTN`、bit8 `NOTRDY`、bit14 `CRC8CHK`、bit17 `P2P`、bit31 `RX_ENC_EN`（`bcm6856_pon_epon.c:100-114`）[实]；4.19 `lifstat` 的派生地址 `XIF` 未单独打印，但 4.19 `bcmepon`/`wan_serdes_config: AE_10G` 初始化即走同序列 [推]。

**XPCSRX（`0x80143000`）**：`+0x00 RX_RST`、`+0x04 RX_INT_STAT`（bit6 CWLOSS）、`+0x0c RX_FRAMER_CTL`（`FRMR_BASE=0x94`，bit0 FEC_EN）、`+0x10 RX_FEC_CTL`（ON `0x13`/OFF `0x4`）、`+0x48 RX_STATUS`（**bit5=CWLOCK**）、`+0x5c RX_FRAMER_STATE`、`+0x90 FEC_CW_FAIL_CNT`、`+0xc4 64B66B_FAIL_CNT`、`+0x108 IDLERAM_INIT_DONE`（bit4）（`bcm6856_pon_epon.c:115-127`、`EPON_XPCSRX_AG.c`）[实]。
4.19 AE_10G 成功态：`0x80143048=0x20`（CWLOCK=1，其余 CWLOSS/bad_sh/LOS/rogue/high_ber 全 0）、`0x80143004=0x20`、`0x8014305c=0x6` [实，`03-A-lifstat.txt:40-47`、`15-B-xpcs-int.txt:1-13`]。

**XPCSTX（`0x80143800`）**：4.1.45 `EPON_XPCSTX_AG.c`；4.19 AE_10G 由 `EPON_TOP.RESET` bit5=1 出复位，未写其内部寄存器即能维持对端 10G link [实，`03-A-lifstat.txt`]。字段明细 [待] 于 SFP-2 补查 AG（如 TX reset/偏置/有序集使能）。

**WAN_TOP（`0x80144000`，SerDes/PMI/PMD 外壳）**：6.18 已有定义（`port/support/bcm_wan_serdes.c:45-125`）：`+0x04 GPON_OFF`、`+0x34 RESCAL`、`+0x40 MISC_0`、`+0x44 MISC_1`、`+0x48 MISC_2`、`+0x4c MISC_3`、`+0x50 SERDES_PLL_CTL`、`+0x58 SERDES_PRAM_CTL`、`+0x5c PMI_LP_0`、`+0x60 LP_1`、`+0x64 LP_2`、`+0x68 LP_3`、`+0x6c TOD_CONFIG_0`、`+0xb0 OSR` [实]。
6.18 未定义、但 6856-pon / 4.19 用到：`+0x94 SERDES_STATUS`、`+0x98 GPON_GEARBOX_STATUS`、`+0x9c FORCE_LBE_CTRL`、`+0xb8 SERDES_OVERSAMPLE_CTRL`（**注意与 6.18 的 `0xb0` 冲突，SFP-2 前必须查 4.1.45 `WAN_TOP_AG.h` 核对**）、`+0xbc..0xd0 NGPON_GBOX_*`、`+0xd4 TEN_G_GEARBOX`（`bcm6856_pon_serdes.c:52-180`）[实+待]。

### 1.3 6858 上 AE 模式真正需要读写的寄存器面（最小集）

SFP-2（link only）[推]：
- 只写 `WAN_TOP`：`RESCAL_CFG/STATUS_0`、`MISC_0/1/2/3`、`SERDES_PLL_CTL`、`SERDES_PRAM_CTL`、`PMI_LP_0/3`（PMI 访问）、`TOD_CONFIG_0`、`SERDES_OVERSAMPLE_CTRL`（如 10G gear-box 需要）、`NGPON_GBOX_*`（仅清零 RXEN/TXEN）。
- 只写 `EPON_TOP`：`RESET`、`CONTROL`（只写这两个；XIF/XPCSRX 由 4.19 实测 RESET 出复位后由 XPCSRX framer 默认态即可 CWLOCK；若需显式配置 framer 再写 `XPCSRX+0x0c=0x94`）。
- 只读判据：`WAN_TOP+0x94 SERDES_STATUS`、`XPCSRX+0x48 RX_STATUS`、`XPCSRX+0x04 RX_INT_STAT`。
- **不写** LIF/EPN/XIF/BBH_TX/BBH_RX/DMA/QM/RNR，直到 SFP-3/4。

SFP-3（RX）[推]：`BBH_RX_PON`（`bbh_rx_pon_init` 的等价字段） + `BBH_RX` 目标 VIQ/flow 表 + `RDD_CPU_RX`/ring0（见 §2）。
SFP-4（TX+netdev）[推]：`BBH_TX_PON` + RNR core1 Q7（FPM token）或（后续）`bbh_tx_pon_init` + `rdd_tm_epon_cfg`；`FPM`/`QM`/`DISPATCHER` 现有 xrdp_m3 通道复用。

---

## 2. 问题 2：6858 PON DMA（DMA0/SDMA0）、初始化调用、与 XRDP dispatcher 绑定；6856 序列对照

### 2.1 6858 的 DMA/SDMA 基址与 PON 绑定

- 6858 gen-src `XRDP_DMA_AG.c:2003-2008`：`unsigned long DMA_ADDRS[] = {0x82d2c800, 0x82d2cc00, 0x82d2d000, 0x82d2d400};`（DMA0..DMA3，`base = 0x82d2c800`，4 个 peripheral）[实]。
- `port/rdpa-core/rdp_subsystem/rdp_drv_dma.h:67-150`：`SDMA0_U_THRESH_IN_BBH_ID_PON_VALUE (0x8)`、`SDMA0_U_THRESH_OUT_BBH_ID_PON_VALUE (0x6)`、`SDMA0_STRICT_PRI_RX_BBH_ID_PON_VALUE (0x4)`、`SDMA0_STRICT_PRI_TX_BBH_ID_PON_VALUE (0x8)`、`SDMA0_RR_WEIGHT_RX_BBH_ID_PON_VALUE (0x0)`；**6858 上 PON 的 BBH 绑定是 SDMA0（不是 6856 的 SDMA1/DMA1 `0x82d9a400`/`0x82d99c00`）** [实]。
- 6856 专用宏（`bcm6856_xrdp.h:303-304`）：`BCM6856_XRDP_DMA1 0x099c00`（DDR DMA1，BBH_TX_WAN）、`BCM6856_XRDP_SDMA1 0x09a400`（PSRAM SDMA1，BBH_RX/TX_WAN）；6856 寄存器偏移（`bcm6856_xrdp_main.c:307-314`）：`DMA_NUM_OF_WRITES(p)=0x0004+4p`、`NUM_OF_READS(p)=0x0024+4p`、`U_THRESH(p)=0x0044+4p`、`PRI(p)=0x0064+4p`、`PERIPH_SOURCE(p)=0x0084+4p`、`WEIGHT(p)=0x00a4+4p`、`PTRRST=0x00d0`、`MAX_OTF=0x00d4` [实]。

### 2.2 6856 `bcm6856_xrdp_pon_configure()` 序列（`bcm6856_xrdp_main.c:4212-4598`）[实]

1. 模式/参数检查，EPON/GPON/XGPON/EPON10G；GPON 增加 `PLOAM`/`user_priority3`。
2. `dma1/sdma1` 映射（`priv->xrdp + 0x99c00/0x9a400`，`:4235-4236`）；`DMA_PTRRST=0xffff` 再清 0（`:4284-4291`）。
3. **DMA1（0x82d99c00）**：`NUM_WRITES(0)=0`、`NUM_READS(0)=30`、`U_THRESH(0)=(6<<8)|8`、`PRI(0)=(8<<4)|4`、`PERIPH_SOURCE(0)=0x2e00`、`WEIGHT=0x101`、`MAX_OTF=0x10`（`:4295-4301`）。
   **SDMA1（0x82d9a400）**：`NUM_WRITES(0)=32`、`READS=30`、`U_THRESH=(6<<8)|8`、`PRI=(8<<4)|4`、`PERIPH_SOURCE=0x2e2d`、`WEIGHT=0x101`、`MAX_OTF=0x8`（`:4303-4309`）。
4. `BBH_TX_WAN`（6856 基址 `0x82d10000`+? 由 `txw` 指向；6856 `BCM6856_BBH_TX_WAN` 宏）：每个 8 队列写 `Q2RNR=0`、`PDBASE(i)=(b1<<16)|b0`、`PDSIZE(i)=(s1<<16)|s0`、`PDWKUPH=0`、`PD_BYTE_TH=0x0fff0fff`；`PD_BYTE_TH_EN=0`、`PDEMPTY=1`、`EPNCFG = is_epon ? BIT(3) : 0`、`TS=0`、`MAXWLEN=BCM6856_PON_MAX_MTU`；播种 `FLOW2PORT` 256 项 `BIT(26)|(i<<18)|BIT(16)`（`:4340-4395` 附近）。
5. `BBH_RX_WAN`（6856 基址 `0x82d95800`，`bcm6856_xrdp.h:230`）：`BBCFG=0x00301216`、`DISPVIQ=0x00000706`、`PATTERNDATALSB=EPON?0x88080000:0`、`PATTERNMASKLSB=EPON?0xfffe0000:0`、`EXCLQCFG=EPON?0x00010100:0x00200003`、`SDMAADDR=0`、`SDMACFG=0x00001f20`、`MINPKT0=0x40400e40`、`MAXPKT0=0x07bc07d0`、`MAXPKT1=0x07d007d0`、`SOPOFFSET=HDR_OFF`、`MACMODE=EPON1G?1:EPON10G?3:XGPON?2:0`、`SBPMCFG=0x0f`、`NONETH=0`、`CLK_GATE=0`（`:4405-4445`）。
6. `DSPTCHR`（0x82d80000）只对 VIQ 6/7 增量配置（先临时屏蔽 LAN VQ bits 0..5，避免共享 FLLDES 争用；`:4447-4485`）。
7. 写入 `BBH_PON_TX_CFG`（58？base+?）`def_flow/def_tcont/omci_flow/mode`（`:4560-4580` 附近的 `writeb_relaxed(..., priv->bbh + BCM6856_BBH_PON_TX_CFG+0..7)`）；把 `BBH_PON_TX_CFG` 镜像到 core1 SW 内存 `BCM6856_C1_PON_CFG`（`:4582-4586`）。
8. 最后 `BBH_RX_WAN ENABLE=0x3`（`:4588-4594`），再 `bcm6856_rx_engine_update_locked()`。

### 2.3 6856 RNR core1 Q7 TX（SFP-4 蓝本）[实]

`bcm6856_xrdp_pon_xmit_raw(data,len,wan_flow,tcont_q)`（`bcm6856_xrdp_main.c:4894` 起）：
- 先从 `FPM_ALLOC_POOL2`（`priv->fpm + 0x…`）取 1 个 FPM chunk（`BIT(31)` 有效、`idx=(raw>>12)&0xffff`、`off=idx*FPM_CHUNK_SIZE`），把帧（无 60B Ethernet padding，OMCI 保 MIC）拷入 FPM DDR，`dma_wmb()`。
- 写 core1 runner SRAM 的 Q7 描述符槽（`core1 SRAM + 0x0800 + q*0x200 + sidx*0x10`，16B/槽；`sidx=prod[q]&31`；空槽等待 `be32(slot+0)==0`）：`W0 w1=0x80000000|len`、`W1 egress=0x2e|(tcont_q<<6)`、`W2 w2=wan_flow<<18`、`W3 fpm_idx`；写 `tx_c1_wakeup=0` 敲门铃。
- 另 `bcm6856_xrdp_pon_flush_tcont` 写 `C1_WAN_SEQ/WAN_HOST_CNT`。
- 这是 6856 特有的“直写 RNR 队列”路径（不依赖 image3 US TM）；6858 的 xrdp_m3 已有 RNR core1 SRAM 映射与 ring 操作（`M3-DESIGN` §3/§7），可作为 SFP-4 TX 的蓝本；需要把 `0x2e|(tcont<<6)` 等 egress 编码换成 6858 AG 对应值（**不可直接抄 6856 常量**）[推]。

### 2.4 6858 gen-src 的 PON 初始化（SFP-3 可复用）[实]

- `data_path_init.c:580-607 bbh_rx_pon_init(wan_bbh)`：
  - `ag_drv_bbh_rx_mac_mode_set(BBH_ID_PON, (EPON||XEPON), (XGPON||XEPON))`（EPON=1G 模式；XEPON=10G 模式；GPON/XGPON 额外 PLOAM/user_priority3）。
  - `bbh_rx_cfg(BBH_ID_PON)`（`:475-505`：`normal_viq = bbh_id`（6858 PON=8；特殊映射仅 bbh0/4 交换）、`excl_viq = BBH_ID_NUM + bbh_id`、`disp_bb_id=BB_ID_DISPATCHER_REORDER`、`sbpm_bb_id=BB_ID_SBPM`、SDMA profile 来自 `g_bbh_rx_sdma_profile`）。
  - EPON/XEPON：写 pattern (`EPON_CONTROL_PATTERN_MSB/LSB`、mask)、`pattenoffset=1`、pattern_en=1；最后 `ag_drv_bbh_rx_general_configuration_enable_set(BBH_ID_PON,1,1)`。
- `data_path_init.c:834-930 bbh_tx_pon_init(wantype)`：EPON/XEPON 分支要求 `get_runner_idx(us_tm_runner_image)`（core3/image3），并写 `IMAGE_3_BBH_TX_EPON_QUEUE_ID_TABLE_ADDRESS` / `IMAGE_3_US_TM_WAN_EPON_THREAD_NUMBER` / `IMAGE_3_BBH_TX_EPON_EGRESS_COUNTER_TABLE_ADDRESS` 等，同时设 BBH_TX DMA/SDMA `epon_urgent=1`，并按 `g_epon_pd_fifo_size`/`g_epon_pd_wkup_threshold` 组 `epon_pd_fifo_base[]`。**依赖 stock CFE 固件的 image3 us_tm 任务** [实+待：需静态确认 CFE fw 中存在该线程]。
- `rdd_tm_epon_cfg()` 在 `data_path_init.c:2392` 被 `data_path_init_fiber` 调用（EPON 模式）；`data_path_init_fiber` 还调用 `rdd_mac_type_cfg`、`dispatcher_reorder_wantype_init`、`qm_wantype_init`、`rdd_ghost_reporting_*`、`rdd_ag_us_tm_bb_destination_table_set`、`rdd_ag_us_tm_bbh_tx_fifo_size_set`（`:2357-2410`）[实]。
- **DMA/SDMA 的 6858 PON 初始化调用**：gen-src 没有单独给 PON 的 DMA 初始化；DMA 初始化在 `dma_sdma_init()`（`data_path_init.c:1106`，由 `data_path_init()` 在 `:2512` 调用），BBH_RX_PON 的 SDMA profile 在 `bbh_rx_cfg` 里只写寄存器字段；因此 C2 可复用 LAN `data_path_init()` 已完成的 DMA，只需对 PON 的 BBH/SDMA 字段按 6856 序列补写（或直接调用 `bbh_rx_pon_init`）[推]。

### 2.5 6856 RX ring 机制 vs 6858 xrdp_m3

- 6856：`BCM6856_XRDP_BBH_RX_WAN 0x095800`（`bcm6856_xrdp.h:230`）、`BCM6856_BBH_RX_RING 0x0800`（64×16B BE，`:131-132`）；`bcm6856_rx_engine_update_locked`（`:1996-2047`）使能 NAPI/IRQ/hrtimer；PON RX 在 `bcm6856_rx_poll` 中通过 `bcm6856_pon_rx_intercept`（`:1361-1420`）拦截 PLOAM/OMCI/MPCP/OAM，其余帧交给 `port 6 (pon0)` netdev。
- 6858 xrdp_m3：已有 CPU RX core1 的 `data ring0` + `feed ring16`、BBH_RX LAN 通道、vport/flow 表（`M3-DESIGN` §3/§7）。SFP-3 最小方案：把 PON 帧送进现有 ring0（新增一个 PON flow，vport/port 映射到新 netdev `m3pon0`），或仅先用 `diag` 计数确认 BBH_RX_PON→VIQ8→dispatcher→ring0 路径；具体 VIQ 编号以 6858 gen-src 的 `normal_viq=bbh_id=8`/`excl_viq=BBH_ID_NUM+8` 为准（**不要套用 6856 的 VIQ6/7**）[推+待]。

---

## 3. 问题 3：6858 AE SerDes 设计（10G 首选 / 1G）

### 3.1 参与块与 PMI

- `WAN_TOP` `0x80144000`，窗口 0x1000（6.18）/0x200（6856）。
- PMI：`WAN_TOP_PMI_LP_0=0x5c` 写命令/地址/数据，轮询 `PMI_LP_3=0x68` 的 ACK/ERR（6.18 `wan_pmi_xfer` `:190-247`：`LP0_EN 0x2`、`LP0_WRITE 0x1`，超时 `pmi_timeout_us=500`）。
- PMI 地址编码（6856）：`WAN_PMI_LANE_PLL0=0x0800`、`PLL1=0x0900`；`EAGLE_REG_*`（`bcm6856_pon_serdes.c:58-120`）：`AMS_PLL_CTRL_9=0xd0b9`、`_0=0xd0b0`、`_1=0xd0b1`、`_2=0xd0b2`、`_4=0xd0b4`、`_7=0xd0b7`、`_8=0xd0b8`、`PLL_SELECT=0xd08d`、`PLL_CAL_CTL_7=0xd127`、`PLL_CAL_STATUS=WAN_PMI_REG_PLL_LOCK`、`TX_PI_LMM`、`OSR_MODE_CTRL`、`TX_PI_CTRL_0`、`CDR_CTRL_0/1/2`、`DSC_SM_CTRL_7/8`、`RX_AFE_PEAKING/CTLE/VGA`、`TX_FIR_CTRL`、`TX_DRIVER`、`CORE_PLL_DP_RST`、`RX_PI_CTL/RX_PI_BIN_M/P1`、`SIGDET_CTRL_1/2/3` [实]。
- **微码事实**：4.1.45 的 Eagle ONU10G 是 PMI 寄存器配置序列（`eagle_onu10g_src/` 5 个 .c + `eagle_onu10g_ucode_image.h`）；6856-pon 已把 1G 与 10G-asym 序列固化为 PMI op 表，可直接复用结构。**4.19 的 `AE_10G` 走的是 4.1.45 `wan_serdes_config`（日志 `gponSerdes: wan_serdes_config: SERDES: Wan type: AE_10G`，`ae19/evidence/patchAB/26-Cp-dmesg-ae.txt:10`），即同一套 fw 序列已证明 6858 上可 10G** [实]。

### 3.2 4.1.45 模式参数（`pon_drv_epon_init.c:95-147`）[实]

| 模式 | `mode` | 参考时钟 | PLL | clk90 | p1 | ratio |
|---|---|---|---|---|---|---|
| EPON_1_1 | EPON_1_1 | LCREF(50 MHz) | ONE_PLL | 32 | 0 | 0 |
| AE_2_2 | AE_2_2 | LCREF | ONE_PLL | 32 | 0 | 0 |
| EPON_10_10 / **AE_10_10** | 0x24 / 0x23 | LCREF | ONE_PLL | 32 | 0 | 0 |
| EPON_10_1 | EPON_10_1 | LCREF | TWO_PLLS | 32 | 0 | 5 |

`serdes_init`（`pon_drv_epon_init.c:151` 起）`AE_10_10`/`EPON_10_10` 分支：`vco_div2/4=0`、`force_kvh_bw=1`、`kvh_force=1`、`fracn_sel=1`、`ditheren=1`、`fracn_div=0x10000`、**`fracn_ndiv=0x0ce`**、`pll_mode=0x2`、`rx/tx_osr_mode=0`；`AE_10_1`：`rx_pll_sel=1/PLL1`、tx ndiv 0xc8/rx 0xce、mode 5、tx_osr 7；`AE_2_1`：ndiv 0xc8 mode 5 [实]。
`pon_drv.c:185-187` 枚举名：`SERDES_WAN_TYPE_AE`（"AE"）、`AE_2_5G`、`AE_10G`；`pon_drv_epon_init.c` 在 `CONFIG_BCM96858` 下：`AE_2_2` 写 `MISC.3.EPON_GBOX_AE_2P5_FULL_RATE_MODE=1`，`EPON_2_1/AE_2_1` 写 `EPON_GBOX_PON_RX_WIDTH_MODE=1`，`EPON_10_10/AE_10_10` 写 `WAN_MISC.LASER_MODE=1/WAN_INTERFACE_SELECT=1` [实]。

### 3.3 6856-pon 的已验证序列（可抄的骨架）[实]

`bcm6856_pon_serdes.c`：
- `serdes_bringup_epon1g_locked`（`:854`）+ `eagle_epon1g_pre_lock_ops`（25 条）：WAN_TOP 设置（laser off → rescal → 关 NGPON/TEN_G → MISC_0/1/2=0、MISC_3=MEM_REB|laser_invert → PLL_CTL=0 → PLL_CTL=0x105 → 逐位释放 MISC_2 resets → `MISC_2 |= AE_2P5_CLK | (7<<RX_OSR) | (7<<TX_OSR)` → `MISC_3 |= LASER_MODE_EPON1G` → `OVERSAMPLE_CTRL=2` → 25 条 PMI（PLL0 on，PLL_CTRL_8=0xcc80/0xfff3，OSR_MODE_CTRL=0xc077，CDR_CTRL_2=0x00f0，AFE 等，尾 `CORE_PLL_DP_RST`) → wait PLL lock(false) → finish lane(0xc0) → TOD_CONFIG_0 0x08→0x00）。
- `serdes_bringup_epon10g_asym_locked`（`:967`）+ `eagle_epon10g_asym_pre_lock_ops`（35 条）：MISC_2 `TX_OSR=7, RX_OSR=0`、`MISC_3 |= WAN_IF_SEL_HS | LASER_MODE_EPON10G`、清 `TEN_G_GEARBOX[10:5]` 并置 `RX_CGEN_RSTN|TX_CGEN_RSTN|RX_GBOX_RSTN|TX_GBOX_RSTN|CLK_EN`、`OVERSAMPLE_CTRL=2`；35 条 PMI：PLL0 10.000G（`PLL_CTRL_8=0xcc80/0xfff3`）+ PLL1 10.3125G（`0xcce1/0xfff3`）+ `PLL_SELECT=2`（dual）+ `OSR_MODE_CTRL=0xc070`（TX=7,RX=0）+ CDR_CTRL_2=0x0030 + 尾释放两个 PLL；wait lock(true)；finish lane(0xc0)；TOD 0x09→0x01。
- 辅助：`serdes_ensure_rescal_locked`（读 `RESCAL_STATUS_0`，写 `RESCAL_CFG_RSTB`，poll `DONE`）、`serdes_release_misc2_resets_locked`（按 bit5→bit1 逐位 RSTB）、`eagle_wait_pll_lock_locked`（PMI 读 `PLL_CAL_STATUS` 与 `WAN_TOP_SERDES_STATUS`）、`eagle_finish_lane_bringup_locked(0x00c0)`（`eagle_rx_pi_spacing_locked(clk90=0x20, clkp1=0)` + `eagle_rx_sigdet_dis_locked`）、激光安全门 `serdes_set_laser_oe_locked`（`MISC_3.LASER_OE` 与 `FORCE_LBE_CTRL 0x1` 安全关断；绝不写连续常开）[实]。

**6856 只有 1G 与 10G-asym，没有 10G symmetric（AE_10G）**。因此 10G 首选需基于 4.1.45 `AE_10_10` 参数做对称变体 [推]：
- 用 **单 PLL（PLL0）**：`PLL_SELECT=0`；`PLL_CTRL_8 = 0xcce1 / mask 0xfff3`（与 6856 的 PLL1 10.3125G 同值；4.1.45 `fracn_ndiv=0x0ce`、`fracn_div=0x10000`、`pll_mode=0x2`）；跳过 PLL1 (#2,#8-#12,#17,#18,#20,#35)；`PLL_CTRL_2` init/cal 仅 PLL0；`PLL_CTRL_1=0x00c0`；`PLL_CTRL_4=0x7300`；`PLL_CTRL_7=0`。
- `MISC_2`：`AE_2P5_CLK=1`、TX/RX OSR=0（与 4.19 实测 `MISC_2=0x0100003e` 一致：bit24=1 + resets bit1..5=1，OSR 全 0）；不要 6856 asym 的 `TX_OSR=7`。
- `MISC_3`：`LASER_OE(bit7) | WAN_IF_SEL_HS(bit5) | LASER_MODE=EPON10G(bit2)` = 0xa4（4.19 实测 0xa4，一致）；`MISC_0=MISC_1=0`；`SERDES_PLL_CTL=0x105`（LCREF 50M）。
- PMI CDR/OSR：`OSR_MODE_CTRL` 的 TX/RX 字段应为 0（6856 1G 用 0xc077、asym 用 0xc070；对称 10G 对应值 [待]：需按 4.1.45 `eagle_onu10g_src` 或 6856 表推导；候选 `0xc000`，SFP-2 以 PLL lock/CWLOCK 判据验证）；`TX_PI_CTRL_0=0x2003`、`CDR_CTRL_0=0x0005/0x7ff7`、`CDR_CTRL_2=0x0030/0x1ff3`、`CDR_CTRL_1=0x0690`、`DSC_SM_CTRL_7=0`、`DSC_SM_CTRL_8=0x0010/0xcfff`、AFE PEAKING 7、CTLE 3、VGA 0x8100、TX FIR 0、TX_DRIVER 7/7。
- `EPON_TOP.RESET=0x71`、`EPON_TOP.CONTROL=0x3`（4.19 成功态）；`TEN_G_GEARBOX`（0xd4）如 4.19 未显式配置也能 lock（4.19 成功态未记录该寄存器），先按最小集不写，失败再加 6856 的 `TEN_G_GEARBOX` 使能位 [推+待]。
- **1G AE**：用 6856 `serdes_bringup_epon1g_locked` 25 条（单 PLL、`PLL_CTRL_8=0xcc80/0xfff3`、`OSR_MODE_CTRL=0xc077`、`MISC_2` TX/RX OSR=7、`MISC_3` LASER_MODE=0、`EPON_TOP.CONTROL=0x0`、`RESET=0x71`）；4.1.45 1G AE 的 TX 数据面从未通（旧结论），但 **link（SerDes RX lock + X520 1G link）** 是 SFP-2 可独立验证的 [推]。

### 3.4 4.19 AE_10G 成功态（寄存器快照，作为 SFP-2 黄金判据）[实]

来自 `work/ae19/evidence/patchAB/03-A-lifstat.txt:6-47`（4.19.183，DAC 在座）：
- `SERDES +0x00 STATUS (0x80144094) = 0x0000007d`：`signal_detect=1, energy_detect=1, rx_lock=1, rx_clk_vld=1, tx_clk_vld=1, pll0_lock=1, pll1_lock=0, pmi_lp_error=0`；按 4.1.45 `WAN_TOP_AG.h:690-770`：bit6=PMD_SIGNAL_DETECT_0、bit5=PMD_ENERGY_DETECT_0、bit4=PMD_RX_LOCK_0、bit3=PMD_TX_CLK_VLD、bit2=PMD_RX_CLK_VLD_0（其余 bit0/1 从略，bit1 应为 PMD_PLL0_LOCK）。
- `TOP +0x04 RESET=0x71`、`TOP +0x10 CONTROL=0x3`（`cfg_ten_gig_pon_up=1`、`cfg_ten_gig_pon_dn=1`）。
- `MISC +0x00/4/8/c = 0x0 / 0x0 / 0x0100003e / 0xa4`（`MISC_2`: active_eth_2p5=1；`MISC_3`: LASER_OE=1、WAN_IF_SEL_HS=1、LASER_MODE=EPON10G=1）。
- `XPCSRX +0x48 RX_STATUS=0x20`（st_rx_framer_cwlock=1，其余错误位 0）；`XPCSRX +0x5c RX_FRAMER_STATE=0x6`；`RX_INT_STAT +0x4=0x20`。
- `LIF PON_CONTROL=0x0`（lif_rx_en=0）。
- 对端：Windows 以太网 9（X520-2 #2）`Status=Up, LinkSpeed=10Gbps`（`work/ae19/BENCH10G-X520.md:10-14`）；4.19 `ae10-test/REPORT.md:24-29`：`eth5 carrier=1 speed=10000`、判据 4/4 中。
- 4.19 AE_10G 吞吐（供后续 SFP-4 目标）：板→Win P1 2.15 / P4 2.18 Gbps、Win→板 P4 2.96 Gbps（TCP ~2.2–3.0 Gbps 为 4.19 宿主通路上限，非链路）[实]。

### 3.5 状态判据与最小 AE 10G link 目标

1. `WAN_TOP PMI` 读写 ACK 无 ERR（`SERDES_STATUS` bit7 ACK=1? 实际由 `wan_pmi_xfer` 的 `LP_3.ACK/ERR` 判）[实]。
2. `SERDES_STATUS (0x80144094)`：bit6/5/4/3/2=1；`pll0_lock=1`（bit1）；`pmi_lp_error=0`（bit8）[实]。
3. `XPCSRX.RX_STATUS (0x80143048) bit5 CWLOCK=1` 且 `bit6 CWLOSS=0`，连续 10 s 稳定 [实]。
4. 对端 X520：Windows 以太网 9 `Status=Up`、`LinkSpeed=10Gbps`（`Get-NetAdapter`；ARP 可解析）[实]。
5. 0 Oops/panic；模块在位门禁通过；无 eMMC 写；HA off。

**能否只做最小 AE 10G link bring-up？** 可以：不需要 LIF/EPN/BBH/DMA/RNR/flows；只写 WAN_TOP SerDes + `EPON_TOP` 两个寄存器 +（若需要）XPCSRX framer 默认态；4.19 的 `lifstat` 证明此刻 `LIF PON_CONTROL=0`、`EPON_TOP.RESET/ CONTROL/ MISC_*` 即达 carrier/link [实+推]。

### 3.6 禁用/安全寄存器清单

- **禁止**写 PMD 私有寄存器（PMI `0xd0xx` 页中 Eagle 序列之外的寄存器；`0x80144094`/`0x80144098` 只读；旧 `ae-25g-plan` 已否定的 `0xD0D2` 等 PMD 直写）[实：历史结论]。
- **禁止** `FORCE_LBE_CTRL (+0x9c)` 连续发射（只允许 `0x1` 安全关断或交给 MAC 的 `0x0`）；`MISC_3.LASER_OE` 仅在模块在位 + `pon_laser=1` 显式授权后置位；绝不在模块缺失时打开激光。
- **禁止**在 SFP-2 阶段写 LIF/EPN/XIF TX/RX 使能、BBH/QM/RNR；不写 QM/US TM/image3。
- **禁止**触碰 `EPON_TOP.SCRATCH` 之外的任意“magic”/未定义位；`EPON_TOP.RESET` 只允许 0x71（或显式记录）；写后立即读回。
- **禁止**在 6.18 尚未确认 `OSR` 偏移（0xb0 vs 0xb8）前写 `SERDES_OVERSAMPLE_CTRL`；先读回、比对 4.1.45 AG。
- **禁止** rmmod 后重载 AE（沿用既有硬件铁律：建出 PON/AE 后禁 rmmod，只能冷启）[实]。

---

## 4. 问题 4：`data_path_init_fiber` 与 LAN `data_path_init` 共存、C1 vs C2、编译 flags

### 4.1 静态事实

- `xrdp_m3_probe.ko` 编译 flags：`port/xrdp/Makefile:5` include `port/rdpa-core/sdk-flags.mk`；`:8` 过滤 `-DCONFIG_DHD_RUNNER`；`:57` `ccflags-y += $(SDK_INC) $(SDK_DEFS) $(BCM_KF_DEFS)`；`sdk-flags.mk:30-31` 含 `-DEPON`、无 `_CFE_REDUCED_XRDP_` [实]。
- `nm port/xrdp/xrdp_m3_probe.ko`：`T data_path_init_fiber (0x12248)`、`T data_path_init (0x12620)`、`T data_path_init_basic (0x12760)`、`T data_path_init_gbe (0x12570)`、`T rdd_tm_epon_cfg (0xbca8)`、`t bbh_tx_pon_init (0xf2e4)`；`bbh_rx_pon_init` 无独立符号（内联进 fiber）；**`__ksymtab` 中无上述符号**（未 `EXPORT_SYMBOL`）[实]。
- `data_path_init_fiber(int wan_bbh)` 内容（`data_path_init.c:2357-2410`）：`rdd_mac_type_cfg` → `bbh_rx_pon_init` → `bbh_tx_pon_init` → `dispatcher_reorder_wantype_init` → `qm_wantype_init` → `rdd_ghost_reporting_mac_type_init` + `timer_set` → `rdd_tm_epon_cfg()`（仅 EPON）+ `rdd_ag_us_tm_bb_destination_table_set` → `rdd_ag_us_tm_bbh_tx_fifo_size_set`；后续还有 `rdd_ghost_reporting_mapping_queue_to_wan_channel` 等 [实]。
- LAN 路径：`data_path_init()`（`:2547`）→ `data_path_init_basic` 等；`bbh_rx_init()` 只循环 `BBH_ID_FIRST..BBH_ID_LAST_XLMAC`（`:622-637`），**不碰 BBH_ID_PON (8)**；`data_path_init()` 不含 `bbh_*_pon_init`/`rdd_tm_epon_cfg` [实]。
- 6858 PON 的 BBH 物理窗口 `0x80170000/0x80172000` 不在 xrdp_m3 常规 remap 窗口内；`xrdp_m3_probe_main.c:1451/1562/1600/10362` 有 `WANBBH_IDX`/`wan_map_ok`/`BBH_ADDRS[8]` 重映射逻辑（仅 `wan_map_ok=1` 时映射并写 PON 时钟门控）；M9 设计明确警告未 remap 时 `BBH_*_ADDRS[8]` 循环会 bus error [实]。

### 4.2 共存冲突评估

| 项目 | C1（直接调 `data_path_init_fiber(MAC_TYPE_XEPON)`） | C2（手工最小 PON） |
|---|---|---|
| BBH_RX_PON / BBH_TX_PON | 全量配置，含 `bbh_tx_pon_init` | 只做 RX（`bbh_rx_pon_init` 或手写寄存器）；TX 走 core1 Q7 |
| image3 US TM / `rdd_tm_epon_cfg` | 需要（`IMAGE_3_US_TM_WAN_EPON_THREAD_NUMBER`、`rdd_tm_epon_cfg`、`us_tm` BB dest/FIFO） | **不需要**（C2 TX 绕开 US TM） |
| QM/Dispatcher 全局 | 调用 `qm_wantype_init`、`dispatcher_reorder_wantype_init`、`rdd_ghost_reporting_*`，可能改动与 LAN 共享的 QM/VIQ/队列配置（**未验证对 LAN1/LAN4/WAN0 的影响**） | 只增量写 BBH_RX_PON 寄存器/新增 PON flow，影响面小 |
| RNR core1 / ring0 | 可能重新初始化 flow/ring 表（`rdd_mac_type_cfg` 等） | 复用现有 RNR core1/ring0，只加 flow |
| FPM/GBPM/内存 | 新增 US TM/US 队列资源；FPM/GBPM 需实测 | 不增 GBPM；TX 用现有 FPM pool token |
| stock CFE 固件 | 依赖 image3 us_tm 任务存在（`M9-stage3-port-map.md:209` 仅给出 core3=image3 映射，未在板测确认线程）[待] | 不依赖 image3（TX 走 core1 Q7） |
| 风险 | 高（可能破坏已通的 LAN/WiFi/WAN0；调试困难） | 中（需手写 6858 常量/flow） |

结论：**选 C2**。C1 留作 SFP-4 之后的“完整 WAN/OMCI”远期选项；SFP-3 前必须静态核对 `qm_wantype_init`/`dispatcher_reorder_wantype_init`/`rdd_mac_type_cfg` 的副作用（[待]），以及 `g_bbh_rx_sdma_profile` 的初始化位置（`dpi` 初始化路径）[待]。

### 4.3 C2 最小调用/寄存器集

1. 在 `xrdp_m3_probe_main.c` 增加模块参数（默认关闭，沿用现有 `stage=3` 流程）：
   `pon_mode=0`（0=off,1=ae10,2=ae1,3=epon10g/2.5g 预留）、`pon_laser=0`、`pon_psp=0`、`pon_dbg=0`。
   在 `lport_bringup`、`bbh` 等完成且 `wan_map_ok=1` 后、`netdev` 注册前（或独立 work）执行 PON 步骤。
2. `bcm_support_probe`/`bcm_wan_serdes.c`：
   - 扩展 `serdes_wan_type_t`（现仅 `NONE/GPON`，`bcm_wan_serdes.c:158/610` 判非 GPON 直接 `-EOPNOTSUPP`）加入 `AE_10G`、`AE_1G`（值对齐 4.1.45 的 `AE_10G=0x23?`/`AE_1_1`，`pon_drv_serdes_util.h:106-107` 可见 `AE_10_1 0x23/AE_10_10 0x24` 等，SFP-2 静态核对 `SERDES_WAN_TYPE_*` 枚举）[待]。
   - 新增 WAN_TOP AE PMI 序列：10G 对称（§3.3 单 PLL）、1G（6856 表）；提供 `wan_serdes_config(SERDES_WAN_TYPE_AE_10G/AE)`（已导出 `EXPORT_SYMBOL`，`Module.symvers` 有）。
   - 新增只读状态导出/打印：`SERDES_STATUS`、`XPCSRX.RX_STATUS`。
3. `xrdp_m3_probe_main.c` 调 `wan_serdes_config(AE_10G)` + `epon_ae_link_init()`（只写 `EPON_TOP.RESET=0x71`、`CONTROL=0x3/0x0`，读 XPCSRX；用 ioremap 映射 `0x80140000`+`0x80144000`，需先 `WANBBH`/clock 或仅 EPON 块时钟？——EPON_TOP 时钟门控是否已由 CFE 打开 [待]；先按 4.19 直接 ioremap 读写验证，若 bus error 则先查 `EPON_CLK_PRG_SWCH`/PMC 时钟门控）。
4. SFP-3（RX）：在 `wan_map_ok` 映射 `BBH_RX_PON`（0x80172000）后，调用 `bbh_rx_pon_init(MAC_TYPE_XEPON)`（同模块内可直接调用；注意它依赖 `g_bbh_rx_sdma_profile`/`p_dpi_cfg` 已由 LAN `data_path_init()` 初始化）或按 6856 表手写 `BBH_RX_PON`；随后在 RDD CPU RX flow/vport 表加一条 PON flow → ring0（复用 LAN `def_flow` 机制，新增 `m3pon0` 端口映射；具体表项 [待] 于 SFP-3 静态设计）。
5. SFP-4（TX+netdev）：仿 6856 `bcm6856_xrdp_pon_xmit_raw`，用 xrdp_m3 的 RNR core1 SRAM 写 Q7 描述符 + FPM token；`m3pon0` netdev（`ndo_start_xmit` → FPM chunk → core1 Q7）；RX 方向把 PON flow 的 skb 送 `m3pon0` 或 bridge。需 6858 AG 的 `BBH_TX_WAN` egress 编码（`0x2e|(tcont<<6)` 对应值）与 `BBH_PON_TX_CFG` 布局 [待]。

---

## 5. 问题 5：scratchpad / `WanOEMac`/`WanRate` 注入、auto_init/rdpa_gpl 调用、PON 触发者

### 5.1 现实

- PSP 在 6.18 由 `port/support/compat_shims.c:133-210` 实现为**内核 RAM 键值库**（`BCM_PSP_MAX_KEYS=16`，key 32B，val 32B；`kerSysScratchPadGet/Set`，`EXPORT_SYMBOL`，见 `port/support/Module.symvers:67`）。
- 默认值只由 `port/rdpa_gpl/bcm_rdpa_mw_sys_init.c:166/330/355/385`（`scratchpad_get_or_init(RDPA_WAN_TYPE_PSP_KEY..., "GBE"...`）填充；`bcm_wan_serdes.c:659-676` 的 `wan_serdes_scratchpad_get` 读取 `RDPA_WAN_TYPE_PSP_KEY/WAN_RATE_PSP_KEY/WAN_OEMAC_PSP_KEY`。
- M8 现役镜像（p180/p190/p191/p192 系）：`M8-e4-image.md` 记录 p180 删 `rdpa_core_probe.ko`（4,466,984 B）、`40-bcm6858-drivers` 只保留 `bcm_support_probe`+`bdmf_probe`；`60-xrdp-m3` overlay 只加载 `bcm_lport_phys` + `xrdp_m3_probe`；`M8-WRAPUP.md` 当前状态 p191w/p192m 已经跑通 LAN1(5G)/WAN0/LAN1-4。因此：
  - `rdpa_gpl_probe`/`bcm_enet_probe` 未加载 → **PSP store 无默认键**；
  - `wan_serdes_auto_init()` 唯一调用点在 `port/enet/enet.c:1769/1789` → **不会执行**；
  - 但 `bcm_wan_serdes.c` 已编进 `bcm_support_probe.ko` 且 `wan_serdes_config()` 已导出 [实]。
- 注意：仓库 `immortalwrt/staging_dir/.../root-bcm6858/etc/modules.d/40-bcm6858-drivers` 仍有 `rdpa_core_probe`/`rdpa_gpl_probe` 行（那是全量 rootfs 基线，不是 p180+ 内存启动镜像的内容；M8 镜像以 `port/owrt-test/p192m_overlay` 为准），不要据此假设 rdpa_gpl 已加载 [实]。

### 5.2 注入设计（不改 eMMC）

- **推荐**：PON 初始化由 `xrdp_m3_probe` 的模块参数驱动，不依赖 scratchpad/auto_init：
  - `pon_mode=off|ae10|ae1|...`（默认 off）；`pon_psp=1` 时在 xrdp_m3 init 中调用 `kerSysScratchPadSet("WanOEMac","EPONMAC",…); ("WanRate","1010"/"0101"); ("RdpaWanType","EPON"/"XEPON")`（键名以 `bcm_OS_Deps.h` 的 `RDPA_*_PSP_KEY` 为准 [待]），供任何后续读取者与诊断；
  - `pon_laser=1` 才允许开 laser（默认 0，SFP-2 只用 link 所需最小状态；若 link 需要激光，则在 `pon_laser=1` + 模块在位时写 `MISC_3`）。
  - 参数通过 `60-xrdp-m3` overlay 一行传入（同现有 `stage=3` 写法），内存启动 TFTP 每次可改，不触及 eMMC。
- 若未来要复用 `wan_serdes_auto_init()`：需同时加载/启用 `bcm_enet_probe` 或改由 xrdp_m3 调 `kerSysScratchPadSet` 后再调 `wan_serdes_auto_init()`；当前不采用（`bcm_enet_probe` 会抢 LAN/PHY，禁止与 xrdp_m3 同载 [实：既有结论]）。
- 早期用户态（init 脚本）方案：需内核暴露写 PSP 的 sysfs/debugfs 入口（新增代码）；不如模块参数直接，不推荐。

### 5.3 触发者结论

- 代码触发者：`xrdp_m3_probe`（新 `pon_mode` 参数；同模块直接调用已编入的 `bbh_rx_pon_init` 等；SerDes 通过 `bcm_support_probe` 导出的 `wan_serdes_config`）。
- 模块加载顺序：`bcm_support_probe`、`bdmf_probe`（40-bcm6858-drivers）→ `bcm_lport_phys` → `xrdp_m3_probe`（60-xrdp-m3）→ dhd 等；PON 步骤放在 xrdp_m3 的 `stage=3` 完成 `data_path_init()`/`wan_map_ok` 之后。
- 失败策略：任一步失败打印 `XRD_RC` 并**不**开 laser、不注册 PON netdev；不影响 LAN/WiFi 既有路径。

---

## 6. 问题 6：SFP I2C/GPIO 与最小 bit-bang EEPROM 只读方案

### 6.1 引脚/板级事实

4.19 DTS（`/home/enthlinn/bgw-cfe/work/k419-config/evidence/3175_bgw320_505.dts`，及 `work/fw-unpack/dtbs/3175_bgw320_505.dts`）[实]：
- `xfp_sfp` 节点（`:3934-3946`）：`compatible="brcm,sfp"`；`i2c-bus=<0x6c>`（0x6c 是 `i2c0` 节点 phandle）；`los-gpio=<0x0b 0x31 0x00>`（GPIO49, flag 0）；`tx-power-gpio=<0x0b 0x3b 0x00>`（GPIO59）；`power-en-gpio=<0x0b 0x11 0x01>`（GPIO17, active high）；`power-flt-gpio=<0x0b 0x3f 0x01>`（GPIO63, active high）；`mod-def0=<0x6a 0x20 0x02 0x0c>`（0x6a=`bca_extintr0` 控制器 phandle，4 个 cell 的绑定源码未找到 [待]）；`pinctrl-names="tx-sd"`、`pinctrl-0=<0x6b>`（`a_rogue_onu_in_pinmux` pins=56 func=2）。
- `gpio` 节点（`:1744`）：`reg=<0x00 0x500 0x00 0x20 0x00 0x520 0x00 0x20>`（dir/data），`ngpios=0x76`(118)，phandle `<0x0b>`；`bca_extintr0`：`num_ext_intr=8`，`external_interrupts=<0x69 0x6a 0x6b 0x6c 0x6d 0x6e 0x30 0x31>`（105,106,107,108,109,110,48,49）。
- 两个 I2C 控制器：`i2c0` `brcm,bcm63000-i2c` reg `0x2100`（0xff802100），pins 23/24（`i2c_2_scl/sda`，func 1）；`i2c1` 同 compatible reg `0x5a800`（0xff85a800），pins 26/25（`a_i2c_scl/sda`，func 1）；无 i2c aliases。
- 4.19 运行实测：**/dev/i2c-0 的 0x50 NAK，/dev/i2c-1 的 0x50 有 EEPROM**（byte0=0x03，byte2=0x21 铜缆，byte8=0x04 10GBASE-CU，bytes20-23="OEM "；`work/ae10-test/REPORT.md:5-9`、`work/ae19/evidence/patchAB/17-sfp-status.txt:1-9`）；#164 补丁（`work/hnd17-sfp-i2c-bus1-downstream-164.patch:9-15`）亦称“铜 SFP-GE-T 在 i2c bus 1”。Linux 按 DT 顺序一般 i2c0→bus0、i2c1→bus1，故 **倾向 EEPROM 在 i2c1（0xff85a800），GPIO SCL=26 / SDA=25**；但 DTS `xfp_sfp.i2c-bus=<0x6c>`（i2c0 节点）与此不一致，**SFP-1 必须只读扫描确认**（先 25/26，NAK 再试 23/24）[实+待]。
- BGW320-505 4.1.45/6.18 boardparms（`port/support/boardparms.c:1579-1605`）：`bp_usGpioI2c2Scl=GPIO23_AH`、`bp_usGpioI2c2Sda=GPIO24_AH`（i2c0/"i2c_2"）；`bp_usGpioWanSignalDetected=GPIO49_AH`（=los-gpio）；`bp_usGpioPonTxEn=GPIO59_AH`（=tx-power-gpio）；`bp_usExtIntrOpticalModulePresence=BP_EXT_INTR_3|EDGE|BOTH`；`bp_usGpio_Intr=GPIO32_AL`（模块在位中断）；`bp_usRogueOnuEn=GPIO56_AH`；`bp_usGpioOpticalModuleFixup=GPIO55_AH`；`bp_usI2sSdata=GPIO59_AH`（**与 PonTxEn 共用 59，冲突**）、`I2sSclk=GPIO60`、`I2sLrck=GPIO61`；`bp_usGponOpticsType=BP_GPON_OPTICS_TYPE_LEGACY`。`sfp_dserdes0_mod_def_0/1` pins 24/25 func 7、`sig_det_0/1` pins 57/58 func 6（DTS，属另一组/未用于 BGW320 的 xfp_sfp 节点）[实]。

### 6.2 6.18 现状

- `immortalwrt/target/linux/bcm6858/config-6.18`：仅 `CONFIG_I2C=y`、`I2C_BRCMSTB=y`（BRCMSTB 是 7xxx SetTopBox IP）、`PINCTRL=y`；无 `PINCTRL_BCM63XX`/`GPIO_BCM63`/`I2C_BCM63000`；6.18.69 树 `drivers/i2c/busses` 无 `i2c-bcm63000`，`drivers/pinctrl/bcm` 无 `bcmbca-pinctrl`，`drivers/gpio` 无 63xx 驱动；`700-arm64-dts-bcmbca-add-bgw320-505.patch` 无 i2c/pinctrl/gpio 节点 [实]。
- 已导出可用：`bcm_gpio_get_dir/set_dir/get_data/set_data`（`port/support/bcm_gpio_impl1.c:54-89`，`EXPORT_SYMBOL` :59/70/78/89；基于 `GPIO->GPIODir/GPIOio`，由 `bcm_support_probe` 导出），`bcm_set_pinmux` 等价操作在 4.1.45 `work/sdk/shared/opensource/drivers/bcm_pinmux_impl1.c:56-62`（写 `GPIO->TestPortBlockDataMSB=0`、`TestPortBlockDataLSB = pin | (mux<<PINMUX_DATA_SHIFT)`、`GPIO->TestPortCmd = LOAD_MUX_REG_CMD`），或 4.19 `pinctrl` 节点直接寄存器 `0xff800554`（3×32b，布局 [待]：需从 4.19 `pinctrl-bcmbca` 源码/4.1.45 `bcm_pinmux.c` 查）[实+待]。
- `bcm_gpio_set_dir(pin, 1)` 为输出（4.1.45 `wan_serdes_config` 对 TX_LASER_ON_OUT 的用法），`set_data` 驱动电平；GPIO 节点物理 `0xff800500`（dir）/`0xff800520`（data）[实+推]。

### 6.3 最小 bit-bang 只读方案（SFP-1，不实现）

写域：新增 `port/support/sfp_i2c_bb.c`（或独立小模块 `port/sfp/`），编译进 `bcm_support_probe`（复用 `bcm_gpio_*`），通过模块参数/`debugfs`（只读）加载后触发一次扫描：
```c
/* 伪代码（SFP-1 设计，不落地） */
#define SFP_SCL 26   /* 待确认：或 23 */
#define SFP_SDA 25   /* 待确认：或 24 */
/* 开漏模拟：低 = set_dir(out) + set_data(0)；释放 = set_dir(in)（靠 SFP 总线外部上拉） */
static void scl(int v); static void sda(int v); static int sda_get(void);
/* 5us 半周期（udelay(5)）；start: SDA↓ while SCL=1；stop: SDA↑ while SCL=1； */
/* write8(addr<<1 | rw) -> ack；write8(offset=0)；repeated start；read 128 bytes（A0 读，最后 NAK+stop） */
/* 仅打印 byte0/byte1/byte2/byte8 与 20..35 ASCII；绝不写 EEPROM； */
/* 门禁：先读 GPIO32（_AL，0=在位）与 GPIO49；不在位 → 打印 "SFP absent"，不触碰 SCL/SDA、不写 pinmux； */
/* 输出：{present, eeprom_ok, byte0, byte2, type,[10G/1G capability], raw hex} */
```
- 先只读 pinmux/GPIO 方向寄存器（`0xff800500/0xff800520/0xff800554`）并打印；若引脚不在 GPIO 功能，才允许按 4.1.45 方式只写这两个引脚的 pinmux（`bcm_set_pinmux` 等价），写前保存、写后回读；**不写 GPIO59/17/63 等电源/激光脚**（SFP-1 只读 EEPROM 与在位检测，不驱动 TxDis/Power）。
- 读 EEPROM 失败（NAK/超时）→ `eeprom_ok=0`，并保持 `pon_mode=off`；若 `byte0!=0x03` 或 `byte2` 非预期（如 0x00=未知、PON BOSA 类型）→ 仅记录，**禁止 AE**，除非显式 `pon_force=1` 且用户确认。
- 时序：`udelay(5)` 位操作（100 kHz），每次 SCL 高电平前读 SDA 判忙；总耗时 <50 ms；在 workqueue/init 中 `msleep` 不占 ATM。GPIO 位操作在 `bcm_gpio_set_dir/data` 可能非原子（`GPIODir/GPIOio` 读改写），仅单线程执行，且避免与 dhd/其它 GPIO 用户并发；可在 `bcm_support_probe` 内加 mutex [推]。
- 后继（可不做）：若要更稳/更快，再评估移植 4.19 `bcm63000-i2c` 驱动 + DT 节点；当前 bit-bang 足够读 256B EEPROM，且避免新增 I2C 驱动/DT 改动。

---

## 7. 实施顺序、写域、判据、风险、工作量

| 步骤 | 内容 | 写域（文件路径） | 板测判据（带外串口） | 主要风险 | 量级 |
|---|---|---|---|---|---|
| SFP-0 | 本文件（静态六问） | `docs/plans/M8-sfp-design.md`（新增，已交） | 不适用 | 静态推导项已标 [待] | 已完成 |
| **SFP-1** | EEPROM 只读 + 在位/引脚确认（1 轮冷启，只读） | 新增 `port/support/sfp_i2c_bb.c`；`port/support/Makefile`、`bcm_support_probe.make`（如需加 obj）；`port/owrt-test/p193-build.txt`/`p193-*.py`（下次构建）；结果 `docs/plans/M8-sfp-sfp1-results.md`（新增） | `dmesg` 出现 `sfp: present=1 eeprom_ok=1 byte0=0x03 byte2=0x??`；打印 GPIO32/49 与两对引脚扫描（先 SDA=25/SCL=26，再 23/24）；`XRD_RC=0`，0 Oops；`pon_mode=off` 下无任何 AE 写；`devmem` 读回 GPIO 方向/数据前后一致 | pinmux 未知/写错影响其它引脚；GPIO 共享（59=I2S）；I2C 位时序不稳；模块不在位误判；误写 EEPROM（禁止写） | 0.5–1 天，1 轮 |
| **SFP-2** | WAN_TOP AE 10G（首选）/1G SerDes link bring-up，不建数据面 | `port/support/bcm_wan_serdes.c`（AE 类型/PMI 序列/状态导出）、`port/support/bcm_wan_serdes.h`（若有）；`port/xrdp/xrdp_m3_probe_main.c`（`pon_mode` 参数 + 调 `wan_serdes_config` + EPON_TOP/XPCSRX link 步骤，或先独立在 `bcm_support_probe` 参数）；结果 `docs/plans/M8-sfp-sfp2-results.md`（新增） | 读回：`0x80140004=0x71`、`0x80140010=0x3`(10G)/`0x0`(1G)、`0x80144048=0x0100003e`、`0x8014404c=0xa4`、`0x80144094` bit6/5/4/3/2/1=1（期望 `0x7d` 或 1G 对应值）、`0x80143048 bit5=1` 稳定 10s；Windows Ethernet 9 `Status=Up, LinkSpeed=10Gbps`；0 Oops；激光只在 `pon_laser=1`+模块在位时开 | PMI 序列对称变体（OSR_MODE/PLL_CTRL_8）不确定；OSR 偏移 0xb0/0xb8 未核对；EPON 块时钟门控/PMC 未查；写错可能锁死 SerDes 需冷启；无对端模块/光纤则无法验 link | 1–2 天，2–4 轮 |
| **SFP-3** | PON RX 数据面（BBH_RX_PON → dispatcher → RNR/ring0 → `m3pon0` 或 debug 计数） | `port/xrdp/xrdp_m3_probe_main.c`（PON 分支/flow/vport/BBH 映射）、可能 `port/xrdp/gen-src/rdp_subsystem/data_path_init.c` 仅新增 helper（不改 LAN 路径）或直接调用已内联/静态函数；新结果 `docs/plans/M8-sfp-rx-results.md` | 注入/对端 ARP 或广播：`BBH_RX_PON` 计数增长、ring0 出现 PON 帧（reason/vport 标记）、`rx_bytes` 增长；ARP 请求可见；LAN1/LAN4/WAN0 ping 回归通过；wl0/1/2 AP 保持；0 Oops；无 eMMC 写 | VIQ/normal_viq 编号（6858 PON=8）与 flow/vport 表配置错误；`g_bbh_rx_sdma_profile`/`p_dpi_cfg` 初始化时机；误写共享 QM/dispatcher；bus error（WANBBH 未 remap）；与 WiFi/LAN 并发时的 IRQ/GBPM | 2–4 天，2–3 轮 |
| **SFP-4** | TX（FPM→RNR core1 Q7）+ `m3pon0` netdev + Windows 互通/吞吐 | `port/xrdp/xrdp_m3_probe_main.c`（netdev/ops/TX）、`port/xrdp/xrdp_m3_probe.h`、可能 `port/xrdp/xrdp_m3_version.h`；`port/owrt-test/p19x_overlay`（`60-xrdp-m3`/`02_network` 仅在用户确认后）；结果 `docs/plans/M8-sfp-tx-results.md` | Windows `ping` 双向 5/5；ARP REACHABLE；`iperf3` 板→Win ≥1 Gbps（首目标；4.19 已证 2–3 Gbps 可行）、Win→板 ≥1 Gbps；30 min 稳定；wl 手机吞吐无回归（E4 基线 ~230 Mbps 并发）；0 Oops；结束 HA off | 6858 egress/queue 编码与 6856 不同；FPM pool 竞争（dhd/WiFi/GBPM）；RNR core1 Q7 与现有 ring0/feed 调度冲突；netdev 注册/桥接影响 LAN/WiFi；rmmod 不可重载 | 3–5 天，3–5 轮 |

**顺序理由**：SFP-1 零风险且为一切前提（模块是否在位/类型、I2C 引脚）；SFP-2 无需数据面、可独立判 link，失败只需冷启；SFP-3/4 依赖 SFP-2 的 SerDes 与 SFP-1 的门禁，并需在 LAN/WiFi 回归窗口内做（建议 M8 收尾后专门板档；与 `M8-PLAN.md:28` 的 M9+ 定位一致，但 SFP-1/2 可提前并行”。

**回归基线**（每轮 SFP-3/4 必须复核）：p191w/p192m 已知结果——LAN1(5G)/LAN4/WAN0 双向 ping 5/5、DHCP/`wan REJECT`、`wl0/wl1/wl2` AP ENABLED、p182 手机 wl0 ~760 Mbps、p180d 并发 ~230 Mbps 0% loss、GBPM `total=32768`、IRQ36/95/96/97 正常、0 Oops、零 eMMC（`docs/plans/M8-WRAPUP.md` §2）。

---

## 8. 需要用户确认（SFP-0/1 开始前）

1. **SFP 模块类型/料号**：顶部笼里插的是 10GBASE-SR/LR 光模块、10GBASE-CU DAC、还是 1G/2.5G 模块？是否 PON BOSA（是则本路线不适用，STOP）。4.19 曾用 `OEM` 铜 DAC（EEPROM byte2=0x21、byte8=0x04）；现在插的是同一个吗？
2. **光纤/接头**：单模/多模、LC/SC、长度；模块与对端 X520 的速率/波长匹配。
3. **对端确认**：Windows“以太网 9”= Intel X520-2 #2（10G/1G，**不支持 2.5G**）？其当前 `Status`/`MediaConnectionState`；如果模块只支持 1G/2.5G，10G 首目标不成立——1G 可用 X520 1G，2.5G 需换对端。
4. **激光授权**：AE 为点对点连续发光（无 OLT），需要打开 `pon_laser=1`；请确认模块已插好、光纤连接 X520 后再做；是否接受“先在模块在位、EEPROM 可读后，仅 SFP-2 link 测试时短暂开激光”。
5. **AE 口网络角色/IP**：建议独立 `m3pon0`，板 `192.168.77.1/24` ↔ Windows `192.168.77.2/24`（同 4.19 测试），后续再决定 bridge 到 br-lan 或作 WAN；不要占现有 `192.168.1.0/24` 管理网。
6. **维护窗口**：AE 建出后禁止 rmmod，须冷启恢复（TFTP 内存启动）；每轮需 HA 断电重启 + 串口捕获；确认板子归属（避免与他人的 p19x 构建/板测冲突）。

---

## 9. 未决/待补静态项（SFP-1/2 前置）

1. **[待]** 4.1.45 `WAN_TOP_AG.h`（`pon_drv/impl1/wan_top/impl3/ru_gen/`）核对 `SERDES_OVERSAMPLE_CTRL`（6.18=0xb0、6856=0xb8）、`TEN_G_GEARBOX` 0xd4、`SERDES_STATUS` bit0/1 名、`FORCE_LBE_CTRL` 0x9c 字段。
2. **[待]** 4.1.45 `eagle_onu10g_src` 的 10G 对称（AE_10_10）PMI 序列：`OSR_MODE_CTRL` TX/RX=0 的确切值、`PLL_CTRL_8` 派生、TX_PI_LMM/CDR/AFE 参数是否与 6856 asym 相同；可从 4.1.45 `eagle_onu10g_pll_config.c`/`functions.c` 或 4.19 `pmd.ko`/`bcmepon.ko` 的寄存器写日志反推（4.19 有成功态快照但未记录全部写值）。
3. **[待]** 6858 `EPON_CLK_PRG_SWCH`/PMC 对 EPON_TOP/WAN_TOP 的时钟门控：CFE 启动后是否已使能；若未使能，需查 `port/support/bcm_pmc.c` 或 `clkgate` 表（4.19 `lifstat` 能直接读 0x80140000 系列说明至少读通路已通；是否可写需 SFP-2 实测）。
4. **[待]** 6858 `EPON_XPCSTX_AG.h` 的 TX 复位/使能/有序集字段；4.19 只靠 `RESET` bit5 出复位即 link，是否对所有模块/速率成立。
5. **[待]** `bbh_rx_pon_init`/`bbh_rx_cfg` 依赖的 `g_bbh_rx_sdma_profile` 与 `p_dpi_cfg` 在 xrdp_m3 `data_path_init()` 中的初始化点（`data_path_init.c` 内查找）；`normal_viq=8` 对应 6858 dispatcher VIQ 实际编号/使能位（`DISP_REOR_WAN_BBH_VIQ_EN`）。
6. **[待]** 4.19 `pinctrl-bcmbca`/4.1.45 `bcm_pinmux.c` 的 pinmux 寄存器布局（0xff800554 的 3 个 32b 寄存器位域、`LOAD_MUX_REG_CMD` 宏值），以及 GPIO 引脚上电默认是否已是 GPIO 功能（SFP-1 只读先验证）。
7. **[待]** 6858 `BBH_TX_WAN`/`BBH_PON_TX_CFG`/`BBH_TX_PON` 寄存器偏移（6858 `XRDP_BBH_TX_AG.c` 的 `BBH_TX_ADDRS[8]=0x80170000`，与 6856 的 `0x82d10000` 不同）及 6856 `PON` 相关 `writeb_relaxed(..., priv->bbh + BCM6856_BBH_PON_TX_CFG+0..7)` 的 6858 等价地址（用于 SFP-4 TX）。
8. **[待]** 4.19 证据中 `mod-def0=<0x6a 0x20 0x02 0x0c>` 的 `brcm,sfp` 绑定语义与 `bp_usExtIntrOpticalModulePresence=BP_EXT_INTR_3` 对应 GPIO；SFP-1 先用 `bp_usGpio_Intr=GPIO32_AL` 作为在位判据，若不一致则以 EEPROM 可读/不可读为准。
9. **[待]** 若选择“完整 WAN”远期路线：image3 us_tm 任务在 stock CFE fw 中是否存在（`M9-stage3-port-map.md:209` 仅静态映射）；`rdd_tm_epon_cfg`/`qm_wantype_init`/`dispatcher_reorder_wantype_init` 对 LAN 队列的副作用；`rdpa_gpl` 是否需回到镜像（体积 +4.47 MB 与 p192m slack 2.83 MB 冲突）。

---

## 10. 证据索引（关键 file:line）

- 6858 EPON AG 基址/字段：`/home/enthlinn/bgw-cfe/work/sdk-build-41/bcmdrivers/broadcom/char/epon/impl2/driver/BCM6858A0/ru_gen/EPON_EPON_TOP_AG.c`（base 0x80140000）、`EPON_LIF_AG.c`（0x80141800）、`EPON_XIF_AG.c`（0x80142800）、`EPON_XPCSRX_AG.c`（0x80143000）、`EPON_XPCSTX_AG.c`（0x80143800）、`EPON_NCO_ADDR_AG.c`（0x80142000）、`EPON_EPON_AG.h:10-20,43-90`（TOP 寄存器/RESET 字段）。
- 6856 PON 蓝本：`vendor/crysister/bcm685xx-packages/bcm6856-pon/kmod/bcm6856_pon_epon.c:49-240`、`bcm6856_pon_serdes.c:52-180,235-291,300-470,854-910,925-1045`；`vendor/crysister/bcm685xx-immortalwrt/target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6856_xrdp_main.c:307-314,4212-4598,4894-*`；`bcm6856_xrdp.h:131-132,303-304`。
- 6858 gen-src：`port/xrdp/gen-src/rdp_subsystem/data_path_init.c:475-505,580-607,834-930,1106,2357-2410,2547`；`port/rdpa-core/rdp_subsystem/rdp_drv_dma.h:59-150`；`port/xrdp/gen-src/rdp_subsystem/XRDP_DMA_AG.c:2003-2008`；`XRDP_BBH_TX_AG.c:6419-6430`、`XRDP_BBH_RX_AG.c:6343-6354`；`port/rdpa-core/rdp_subsystem/rdp_platform.h:132-154`。
- 6.18 SerDes：`port/support/bcm_wan_serdes.c:45-125,147-160,163-330,456-544,544-650,659-760,961-1025`；`port/support/bcm_gpio_impl1.c:54-89`；`port/support/compat_shims.c:133-210`；`port/xrdp/Makefile:5,8,57`；`port/rdpa-core/sdk-flags.mk:30-31`；`port/support/Module.symvers`。
- 4.1.45 AE 参数：`work/sdk-build-41/bcmdrivers/broadcom/char/pon_drv/impl1/pon_drv_epon_init.c:95-147,151-420,445-491`；`pon_drv/impl1/pon_drv.c:185-187,372-465,749`；`pon_drv/impl1/pon_drv_serdes_util.h:106-107`；`work/sdk/shared/opensource/drivers/bcm_pinmux_impl1.c:56-62`。
- 4.19 证据：`work/ae19/evidence/patchAB/03-A-lifstat.txt:3,6-47`；`15-B-xpcs-int.txt`；`25-Cp-full.txt`；`work/ae10-test/REPORT.md:5-9,24-29`；`work/ae10-test/ae10-run1.log`；`work/ae19/BENCH10G-X520.md:10-14,...`；`work/ae19/evidence/patchAB/17-sfp-status.txt`；`work/hnd17-sfp-i2c-bus1-downstream-164.patch:9-15`；`work/k419-config/evidence/3175_bgw320_505.dts:55-62,229-246,279-286,377-386,1744-1760,3934-3948`。
- 6.18 配置/DTS：`immortalwrt/target/linux/bcm6858/config-6.18:158`（I2C_BRCMSTB）、`immortalwrt/target/linux/bcm6858/patches-6.18/700-arm64-dts-bcmbca-add-bgw320-505.patch`、`port/support/boardparms.c:1579-1605`。
- 当前 M8 状态：`docs/plans/M8-WRAPUP.md`（p180–p192m）、`docs/plans/M8-e4-image.md`、`port/owrt-test/p192m-build.txt`、`port/owrt-test/p192m_overlay/etc/modules.d/60-xrdp-m3`。
