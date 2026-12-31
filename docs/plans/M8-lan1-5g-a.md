# M8 LAN1(5G) 路线 A · P1 结果（m8l1w2，p185）：EXT3 固件上传 + port4 PHY Link Up 5G + RX 到 ring0

- **Task**：`tree-0e595e7135bff284` / `lan1-5g`（lead 指派：C0/C1 只读探测 → P1 路线 A「起 PHY link」；**不做 P2/P3 netdev/TX**，回报后停）。
- **范围**：M8 树（`port/xrdp/xrdp_m3_probe_main.c`、`port/owrt-test/`、`port/xrdp/xrdp_m3_probe.ko`）。**未动 M9 树**（`work/m9-build/owrt-crysister` 工作区干净，HEAD `b42e0a67`）。P1 改动**未 commit**（留在工作区，待 lead 决定）。
- **板子**：BGW320-505（BCM96858/6858）；外壳 **LAN1(5G)** = lport **port4** / XLMAC0_0_10G / BBH_TX4 `0x82d10000` / BBH_RX4 `0x82d12000` / BCM54991L（EXT3，C45 addr `0x1e`）。
- **对端**：Windows **Realtek USB 5GbE Family Controller**（MAC `00-E0-4C-68-00-20`，LinkSpeed 5 Gbps；线接 LAN1 5G）。
- **日期**：2026-12-30（13:52 构建 → 13:56–14:03 上板 1 次冷启）。
- **前置文档**：`M8-lan1-5g-recon.md`（C 调研）、`M8-lan1-5g-probe.md`（p184 只读结果）、`M8-lan1-5g-impl.md`（方案）。

---

## 0. 结论（TL;DR）

**P1 成功：路线 A 的最小改动（M8 xrdp 驱动内直接调用 `bcm_lport_phys.ko` 的 vendor PHY/SerDes/LPORT 框架）在 port4 上把 BCM54991L 拉起来了：**

1. `lport_init_driver` 全链通过：`INTR! MDIO! MSBUS! SERDES! MDIO re-arm! XLMAC! QEGPHY! RGMII! LED!`，`mac_driver_init(LPORT) rc=0`，`mac_dev_init/enable(port=4) rc=0`。
2. **EXT3 固件上传成功**（`_firmware_load_blackfin` → `v_load_5499x`，Blackfin B0 `v01-00-12-2019-06-06`，294720 B / 73680 words，CRC 校验 PASS，`Firmware loading completed successfully`）；随后 `_phy_init` 的 5 条 EXT3 命令 `0x8017/0x8001/0x802e/0x8008/0x8009` 全部 `status=0x0004 PASS`。
3. **PHY link up：`EXT3:XFI:0x1e - Link Up 5 Gbps Full duplex`**（`PHY port=4 addr=30 rc=0 status_rc=0 link=1 speed=5000 duplex=full`，poll[27] 左右，约上电后 149.37 s）。
4. **port4 RX 数据面已经在跑**：link up 后立刻从对端 Realtek USB 5GbE（`src=00:e0:4c:68:00:20`）收到帧（ARP 0x0806、IPv6 0x86dd、IPv4 组播 0x0800）经 **flow 287 → vport 5（M8 命名 LAN4 = port4）** 到 **core1 RX ring0** 并进 `xrdp_m3_rx`（`/proc/interrupts` `xrdp_m3_rx` 计数上升；`lport[4]` 统计 `rx_pkt=24 rx_byte=1940`（152.2 s）→ `rx_pkt=37 rx_byte=3078`（152.85 s）；`copystate[stage3] RX ring0 pkts=24 irqs=12`）。
5. **BBH_TX4 / BBH_RX4 已由 M8 stage3 `data_path_init` 初始化**（p184 时全 0/默认）：BBH_TX4 `RNRCFG1=0x05580555`、`RNRCFG2=0x000403a8`（ptr 0x3a8, **task=4**）、`PDBASE=0x00090000`、`PDSIZE=0x00080008`、`DDRTM=0x38000000`、`DDRCFG@00c=0x20200003`；BBH_RX4 `pkten=1 sbpmen=1 viq=0/4`（raw `00301216 00000400 …`）。
6. **与 C 阶段（p184）对比定位根因**：C 阶段 `0x400d=0`、固件未跑 = **CFE 上传 BCM54991L 固件超时失败**（CFE 串口 `Failed to execute cmd code: 0x8014 / 0x8009`，`No active ports`）。路线 A 用 vendor 框架重传固件 + 初始化后 link 即起，**不需要路线 C 单独无法完成**（数据面仍依赖 M8 stage3 的 data_path 表初始化）。

> 说明：本轮**只做** P1（link + 读值）。**未接 netdev**（`netdev_mode=0`，无 `m3lan*` 接口）、**未测 TX/ARP/ICMP/吞吐**、`xfi_probe` 的 3b/4b 对比读数见 §3.5。下一步 P2 由 lead 决定。

---

## 1. 产物与构建（p185）

| 文件 | 大小 (B) | md5 | sha256 |
|---|---|---|---|
| `port/owrt-test/k618p185.elf` | 43,425,800 | `8a3f1357c720a959c0c985b014636958` | `41fefd925898e060edb64f377d0ed70e8e54b1762e549d67b575e19709234525` |
| `port/owrt-test/k618p185.dtb`（= k618p182.dtb，未改） | 7,661 | `3e9ecab17c3cfdecfec12f151f0342bc` | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` |
| `port/xrdp/xrdp_m3_probe.ko`（strip 后，内嵌 ELF） | 1,663,384 | `ecea1d05cc49213d4971d11a1d3cce46` | `540130b6be1d9656c1cb2908b0a2c8f4bfb41606095b52bf7cdf1b3ed49c0034` |
| `port/xrdp/m3-build/xrdp_m3_probe.ko`（未 strip） | — | — | —（用于 `p184_build.sh` 自动 strip） |

- 构建：`cd port/owrt-test && bash p184_build.sh p185`（复用 p182 打包链：`make -C linux-6.18.69 M=port/xrdp` → `aarch64-…-strip --strip-debug` → `repack_m3.py ../xrdp/xrdp_m3_probe.ko -b k618p182.elf -o k618p185.elf`）。
  - 脚本第二次运行因输出已存在报 `repack_m3.py ERROR: output exists (use --force to overwrite)` → 手工 `python3 repack_m3.py ../xrdp/xrdp_m3_probe.ko -b k618p182.elf -o k618p185.elf -f`（archive: 799 entries, raw 28,685,696, padded 28,685,824, slack 2,884,612, `__initramfs_size` 28,658,688→28,685,824；post-initramfs 校验 OK）。
- DTB 复用 `k618p182.dtb`（= p180d/`k618p185.dtb`，未改 DTS；`loglevel=4` → 上板后 shell 里 `echo 7 4 1 7 > /proc/sys/kernel/printk` 才能看到 `pr_info`）。
- **代码改动**（仅 `port/xrdp/xrdp_m3_probe_main.c`，备份 `/tmp/xrdp_m3_probe_main.c.pre_p185`；详见 `M8-lan1-5g-impl.md` §3.2）：
  1. `XRD_LPORT_PORT_NUM 5`、`XRD_LPORT_PORTS_MASK 0x1f`、新增 `XRD_LPORT_MUX_XFI 7` 与 `XRD_MAC_IF_XFI (13u<<23)`；
  2. `xrdp_m3_port_mux(port)`：port4 → XFI(7)，其余 → GPHY(8)；`mac_dev_add` 用 per-port mux；
  3. `xrdp_m3_phy_drivers_init()`：`lport_ports & BIT(4)` 时 `phy_dev_add(PHY_TYPE_EXT3, 0x1e)` + `e3->phy_drv->bus_drv = bus_drv_get(BUS_TYPE_6858_LPORT)` + `phy_driver_init(PHY_TYPE_EXT3)`（触发固件上传）；
  4. `xrdp_m3_phy_bringup()`：port4 走 EXT3 / addr 0x1e / `PHY_MII_TYPE_XFI` / `XRD_MAC_IF_XFI`，`phy_dev_get`（不重复 add），跳过 C22 `phy_dump_mdio`；EGPHY 原逻辑不变；
  5. `xrdp_m3_xfi_probe()` 增 3b/4b：BBH_TX/RX 的 `bbh_ids[]={0,4}` 对照（不写寄存器）。
- 额外修正：上一版编译告警 `unused variable 'rdbg'`（已在最终 ko 中去掉；最终 `BUILD_RC=0`，仅既有 ddrdrop/psrampkt 告警）。
- p185 ELF/DTB 已拷 `/mnt/c/tftproot/` 与 router `root@192.168.6.2:/tmp/tftp/`，md5 一致（见日志）。

---

## 2. 上板过程与命令（1 次冷启 + 2 次 insmod；未重启）

1. 串口中继 `/mnt/c/temp/com7relay.ps1`（COM9 115200）重启 `startrelay.ps1`（relay pid=31272；旧 30652 被杀）；`hap.py status` 确认板子断电 → `/tmp/p185_boot.py` 冷启（p125_boot，CFE 走 router TFTP）。
   - CFE 日志同 p184：`No active ports`、`Port 1: EGPHY:GMII:0x2 - Link Up 1000 Mbps Full duplex`、`set_port 1`、`ldt k618p185.dtb`、`r k618p185.elf`。
   - 内核 6.18.69 启动，`Press Enter to activate this console` → `BOOT_DONE rc=0`（13:59:31）。
2. `echo 7 4 1 7 > /proc/sys/kernel/printk`；`dmesg -c`；`insmod /lib/modules/6.18.69/bcm_lport_phys.ko`（`LP=0`）；`insmod /lib/modules/6.18.69/xrdp_m3_probe.ko stage=3 enable_writes=1 lport_ports=0x10 phy_init=1 phy_poll=100 phy_poll_interval_ms=100 phy_wait_ms=0 link_cfg=0 netdev_mode=0 diag=0 xfi_probe=1`
   → **失败**：`xrdp_m3: invalid phy_poll=100 (allowed 0..60, 0=skip polling)`（`XFI_RC=255`，模块未加载）。
3. 原样重试（`dmesg -c` 后）把 `phy_poll` 改 **60**、其余相同：
   `insmod … stage=3 enable_writes=1 lport_ports=0x10 phy_init=1 phy_poll=60 phy_poll_interval_ms=100 phy_wait_ms=0 link_cfg=0 netdev_mode=0 diag=1 xfi_probe=1` → **`XFI_RC=0`**（约 143 s：141.2 s 开始固件上传，149.4 s link up + stage3 complete，150.7 s 起 diag，156.8 s XFI-PROBE done；全程无 panic/警告，`dmesg` 无 `Link Down`）。
   - 注：`diag=1` 让 `xrdp_m3_diag_all("stage3")` 在 LPORT bring-up 之后运行，`xfi_probe` 在其末尾执行，所以这里能看到 3b/4b 对照。
4. `lsmod`：`bcm_lport_phys 1318912 1 xrdp_m3_probe`、`xrdp_m3_probe 954368 0`、`bcm_support_probe 110592 4 xrdp_m3_probe,bcm_lport_phys,dhd,bdmf_probe`、`bdmf_probe`、`dhd`；`ip link`：仅 `lo`、`wl0/1/2`（无 `m3lan*`，符合 `netdev_mode=0`）。
5. 观测后 `hap.py off`（`off->OK`）恢复断电态；串口中继与归档见 §6。

---

## 3. P1 关键读值（dmesg/serial 原文摘录，完整见 `board-p185-console.log`）

### 3.1 LPORT bring-up 时序（138–149 s）

```
140.815 xrdp_m3: ===== LPORT bring-up start (lport_ports=0x10, mux=GPHY 0..3 / XFI port4) =====
140.875 lport: mac_drivers_set() rc=0
140.880 lport: mac_dev_add(LPORT=2, port=4, mux=7 XFI) -> ok rc=0
140.887 INTR!
140.889 MDIO!
140.891 MSBUS!
141.084 SERDES!
141.086 bgw_mdio_set_and_wait(569):LPORT MDIO interface is not ready rc=0, fail=1, busy=0   (×2，lport_mdio22_rd 失败)
141.118 MDIO re-arm!
141.120 XLMAC!
141.128 LPORT EGPHY not muxed, skipping init
141.132 QEGPHY!
141.134 RGMII!
141.136 LED!
141.138 lport: mac_driver_init(LPORT) rc=0
141.150 lport: LPORT mac_drv initialized=1 (XLMAC/PHY init done)
141.157 lport: mac_dev_init(port=4) rc=0
141.162 lport: mac_dev_eee_set(port=4, enable=0) rc=0
141.168 lport: mac_dev_mtu_set(port=4, mtu=1522) rc=0 xlmac_rx_max_size=1518->1522
141.177 lport: mac_dev_enable(port=4, rx/tx=1/1) rc=0
```
- `SERDES!` 段（`lport_serdes_init` → `merlin_core_init(core0, VCO 10.3125G)` + `merlin_lane_init(LANE_1)`）内部有一次对 LPORT 核的复位，导致 MDIO CFG 回默认，故中间有 2 条 `fail=1` 的 C22 失败（仅诊断用，无害）；紧接着 `lport_mdio_cfg_rearm`（"MDIO re-arm!"）重写 `free_run=1 div=12` 后 MDIO 正常。`serdes_access.c:495`、`lport_mdio.c:451` 逻辑与日志一致。
- `QEGPHY!` 打印前有 `LPORT EGPHY not muxed, skipping init`（本 load 仅 port4 XFI，无 GPHY 口）— 正常；`lport_leds_init` 也只在非 UNAVAIL 口上工作。
- 注意：`lport_ports=0x10` 使 `lport_mux_init` 只写 port4 = XFI（`LPORT_CNTRL` 读回 `0x210`），port0..3 保持默认 EGPHY；**本轮未初始化其他 LAN 口**（与 C 阶段 restrict 一致）。

### 3.2 EXT3 固件上传（Blackfin B0，vendor 路径成功）

```
141.195 xrdp-m3: PHY EXT3 phy_dev_add(addr=0x1e) -> ok
141.200 EXT3: clause-45 only (PHY_READ/WRITE map to phy_bus_c45_read/write), enabled_phys=0x40000000
141.210 Detecting BCM848xx PHYs... (enabled_phys=0x40000000, phy_desc entries=36, firmware load disabled (A path))
141.291 54991   B0 3590:5095 --> ...（全部 N/A，未插 PHY 的地址不匹配）
141.307 54991L  B0 3590:5085 -->
141.415 EXT3-CFG: matched 54991L  B0 id=0x3590:0x5085 map=0x40000000 -> firmware load
141.423 Loading firmware into detected phys...
141.429 Firmware version: Blackfin B0 v01-00-12-2019-06-06
141.435 EXT3-FW: blob "Blackfin B0 v01-00-12-2019-06-06" 294720 bytes / 73680 words, word[0]=0xea000017 word[1]=0xe59ff018 (expect 0xea000017 / 0xe59ff018)
141.449 EXT3-FW: loading 54991L  B0 (id 3590:5085) into map=0x40000000, 294720 bytes [blackfin path]
141.463–141.521 4× (bgw_mdio_set_and_wait / lport_mdio45_rd fail=1 busy=0) —— 固件上传前 PHY 核复位阶段（与 p65 相同）
141.529 EXT3-PARAM: order=3 orderv=0 trigger=0xf001 upaddr_mode=1 upaddr=0 up_cmd=0x38 skipreset=0 phy_init=0 mode=0 local=0 bcast=0 endian=0
141.542 Firmware version: Blackfin B0 v01-00-12-2019-06-06
141.547 Loading firmware into phys: map=0x40000000
141.559 Upload the firmware into the on-chip memory
145.173 Verify that the firmware has been loaded with good CRC:
145.183 Firmware loading completed successfully
145.189 Firmware loading completed successfully
145.196 xrdp-m3: PHY EXT3 phy_driver_init rc=0 (firmware upload)
```
**发现（需 lead 注意的代码事实）**：`_phy_cfg()` 在 `_firmware_load_blackfin()` 前的打印写死了 `firmware load disabled (A path)`（来源 `bgw_lport_phy_init=0` 的文案），但 **`_phy_cfg` 实际无条件调用 `_firmware_load_blackfin()`**（`phy_drv_ext3.c:3458+`；内层 `bgw_bf_seq=1` / `bgw_bf_order=3` 是模块默认值），所以固件确实被上传了；`bgw_lport_phy_init` 当前只影响文案，不影响是否加载。这与 p65（`EXT3-PARAM:` 后 `phy_init=0` 仍 PASS）一致。
另外：`lport_mdio45_rd` 走的是 INT 模式，上传期间前 4 次读偶发 `fail=1`（p65 也出现），是 PHY 复位/固件未运行窗口的已知瞬态，不影响后续（`_wait_for_cmd_complete` 正常）。

### 3.3 `_phy_init` 命令与 link

```
145.203 xrdp-m3: PHY bring-up start port=4 addr=30 type=EXT3(10) mii=XFI(7)
145.209 xrdp-m3: PHY dev=… port=4 addr=30 mii=7 meta_id=0x680001e bus=6858_LPORT
145.696 EXT3-CMD: code=0x8017 status=0x0004 polls=0 -> PASS
145.702 EXT3-CMD: code=0x8001 status=0x0004 polls=0 -> PASS
145.708 EXT3-CMD: code=0x802e status=0x0004 polls=0 -> PASS
145.723 EXT3-CMD: code=0x8008 status=0x0004 polls=0 -> PASS
145.787 EXT3-CMD: code=0x8009 status=0x0004 polls=0 -> PASS
145.793 xrdp-m3: PHY port=4 addr=30 phy_dev_init pass1 rc=0
145.917 … poll[0] rc=0 link=0 speed=unknown duplex=unknown
…（poll[1..26]，每 120 ms 一次，link=0）
149.337 RX#1 ring=0 vport=5(LAN4) src_port=43 reason=16 rdata=0x0 size=120 dst=33:33:00:01:00:02 src=00:e0:4c:68:00:20 etype=0x86dd
149.375 EXT3:XFI:0x1e - Link Up 5 Gbps Full duplex
149.381 xrdp-m3: PHY port=4 addr=30 rc=0 status_rc=0 link=1 speed=5000 duplex=full (pass2 removed; async_wait=disabled)
149.392 xrdp_m3: lport: port4 PHY bring-up rc=0 (non-fatal)
149.398 xrdp_m3: ===== LPORT bring-up done rc=0 (added=1 enabled=1; lport init NOT reversible) =====
149.408 xrdp_m3: stage3 complete: RX ready + LPORT bring-up OK
```
- 从 `phy_dev_init` 返回（145.79 s）到 link up（149.37 s）≈ **3.6 s**（poll[27] 左右，符合 XFI/5G autoneg + 固件启动时间）；`phy_poll=60` 足够（6 s），若以后要更稳可给 `phy_wait_ms/link_cfg` watcher。
- `_phy_read_status` 读 `0x1e:0x400d`：`link=1`、`mode=(v>>2)&7 = 5`? → 实际由 `_phy_speed_set(10000)` 兼容协商到对端 5G → 驱动打印 `speed=5000 duplex=full`（`PHY_SPEED_5000`）。**即 port4 XFI 模式 + 5G USB NIC 协商为 5 Gbps**（对端 USB NIC 规格即 5GbE，故不是 10G；这与 Windows `LinkSpeed 5 Gbps` 互相印证）。

### 3.4 port4 RX 数据面（link up 后立即收包）

- **对端身份**：Windows `Get-NetAdapter`（本机 14:02）：`以太网 10 | Realtek USB 5GbE Family Controller | MAC 00-E0-4C-68-00-20 | LinkSpeed 5 Gbps`。与板侧 `src=00:e0:4c:68:00:20` 完全一致。
- **帧**：`RX#1..#16`（`dump_limit=16` 限流）从 149.337 s 起：`etype=0x86dd`（IPv6 RS/NS/MLD）、`0x0806`（60 B ARP request，dst ff:ff:ff:ff:ff:ff）、`0x0800`（60–63 B IPv4 组播 MLD 等）；解码字段 `vport=5(LAN4)`（`RDD_LAN4_VPORT`；M8 命名 LAN4 = port4）、`src_port=43`、`reason=16`。
- **lport[4]（XLMAC4）统计**（`streaming diag`）：
  - 152.205 s：`rx_pkt=24 rx_byte=1940 rx_uc=6 rx_mc=15 rx_bc=3 rx_fcs=0 rx_ovfl=0 rx_under=0 rx_over=0 rx_jabber=0 rx_fifo=0 rx_drop=0`；`tx_pkt=0`。
  - 152.852 s：`rx_pkt=37 rx_byte=3078 rx_uc=6 rx_mc=23 rx_bc=8`（30 s 窗口内持续增长）。
- **CPU RX ring0**：`DIAG ring data raw=00000280 … entries=64 widx/ridx=…`；`copystate[stage3] RX ring0 pkts=24 irqs=12 errs=0`；`/proc/interrupts`：`36: 110 0 0 0 GICv2 160 Level xrdp_m3_rx`（uptime 265 s 时；持续有中断）。
- **RX flow 表（当前 CFE/M8 def_flow 结果）**：`rx_flow[295] → dest=0 vport=1 cntr=167`、`[289]→vport=2`、`[291]→vport=3`、`[293]→vport=4`、`[287]→vport=5`（cf. `M8-lan1-5g-probe.md`：p184 时 raw `0xa708/0xa710/0xa718/0xa720/0xa728`；与 M8 驱动 `xrdp_m3_flow_maps[]` 完全一致：`256+39/33/35/37/31` → LAN0..LAN4 vport 1..5）。
- **结论**：**port4 的 RX 到 CPU 链路（PHY→XLMAC4→BBH_RX4→flow 287→vport5→core1 ring0→IRQ 36→`xrdp_m3_rx`）已通**；本 load 因 `netdev_mode=0` 未注册 netdev，所以只做 RX# 日志打印（`diag` 下不 DROP）。

### 3.5 XFI-PROBE 对照读数（stage3 完成后，`XFI-PROBE done` @156.85 s）

完整 158 行见 `logs/board-p185-xfi-probe.txt`。关键值（`env: xfi_port=4 lport_ports=0x10 nd_lport_mask=0x2 stage=3 xfi_probe=1 lport_va=0xffff800082c30000 xrdp_va=0xffff800084000000 remapped=1`）：

**1) LPORT**：`lport_cntrl@+0x4000=0x00000210`（`gport_sel[7:0]=0x10`=GPORT_SEL_4、`p4_mode=1`、`timeout_rst_dis=0`；+4=0x00010100）——与 C 阶段/期望 0x210 一致。

**2) XLMAC4（+0x2000）**：
- `CTRL=0x00005003`（tx_en=1 rx_en=1 soft_rst=0 sw_link=1 link_sel=0）
- `MODE=0x00000040`（hdr=0 speed=4=10G/XGMII）
- `TX_CTRL=0x0000c813`，`RX_CTRL=0x00002400`，`RX_MAX=0x000005f2`（=1522，已随 `mtu_size=1522` 更新；C 阶段为 0x5ee=1518），`PAUSE=0xffe1c000`，`EEE=0x00000000`，`TX_SA/RX_SA=0`，`CONF_HI@+0x5204=0`。

**3) BBH_TX4（0xffff800084d10000 = phys 0x82d10000）**：
- `mactype=0`；`ddr bufsize=3 byteresul=0 ddrtxoffset=0 hnsize=32/32`；`rnrsrc 0/0`；
- `rnrcfg1=0x05580555`（tcont=0x555 skb=0x558）；`rnrcfg2=0x000403a8`（**ptr=0x3a8，task=4**）；
- `sbpmcfg`: `freenocntxt=0 specialfree=1 maxgn=12`（raw 0x00000c02）；`ddrtmbasel` addr0=0x38000000 addr1=0；`dfifoctrl` psram=94 ddr=287 psrambase=288（raw 0x12047c5e）；
- `lan pdbase 0x0/0x9`（raw 0x00090000）；`pdsize 0x8/0x8`（raw 0x00080008）；`pdwkuph 0/0`；`pd_byte_th 0x0/0x0 en=0`；`pdempty=1`；`txthresh=0x100/0x49`（raw 0x00490100）；`eee=1`；`ts=1`；
- `txrstcmd`: 全 0（`cntxt/pd/dma/sdma/bpm/sbpm/ok/ddr/sram/skb/sts/req/msg/gnxt/fbn` 都 0）；`dbgsel=0`；`clk_gate`: `bypass=1 timer=200 ka_en=0 ka_intrvl=2 ka_cyc=15`（raw 0x0f20c801）；`dbgcnt` 全 0；
- 原始：`004=17301614 00c=20200003 010=05580555 018=000403a8 020/024=000c0334 028=00000c02 02c=38000000 03c=12047c5e 0b8=0f20c801 400=00090000 450=00080008 604=1 608=00490100 60c=1 610=1`。

**3b/4b) BBH_TX0 / BBH_RX0 对比（U1）**：
- `bbh_tx[0]`: `rnrcfg1=0x05540555`、`rnrcfg2=0x000803ac`（ptr=0x3ac，**task=8**）、`020/024=0x00100700`、`03c=0x1805fcbf`、`608=0x009f015f`；`400=0x00090000 450=0x00080008 604=1 60c=1 610=1`（其余同 TX4：`004=17301614 00c=20200003 028=00000c02 02c=38000000 0b8=0f20c801`）。
- `bbh_rx[4]` raw `000..03c`：`00301216 00000400 0 0 0 0 0 00001a1a 00000606 40404040 06000600 06000600 00000012 0 0 00000003`；`040..07c`：`0 000000ff 0 deadbeef 0 0 0 0 0 0000000f 0 0 0 0 0f20c801 deadbeef`。
- `bbh_rx[0]` raw：`00301216 00000004 … 00000e0e 40404040 06000600 06000600 00000012 … 00000003` / `0 000000ff … 0000000f … 0f20c801 deadbeef`。
- `DIAG bbh_rx[0..7]`：`pkten=1 sbpmen=1(rc_en=0) cfg_rc=0 disp_bb=18 sbpm_bb=48 flowth=255 pkt_max=1536/1536/1536/1536`；`viq=%u/%u` 各实例：`[0]=4/0 [1]=1/1 [2]=2/2 [3]=3/3 [4]=0/4 [5]=5/5 [6]=6/6 [7]=7/7`（注意 [0] 与 [4] 的 viq 首字段不同），`sop=18` 全部。
- **判读**：C 阶段 TX4/RX4 全 0/默认 → p185 stage3 `data_path_init` 已把 TX4/RX4 初始化（`rnrcfg`/`pdbase/pdsize`/`ddr` 符合 recon §5 #3 期望：`PDBASE=0x90000`、`PDSIZE=0x80008`、`DDRTM=0x38000000`、`nbufsize=3`）。TX4 的 runner task=4（ptr 0x3a8），TX0 的 task=8（ptr 0x3ac）——**U1 定案：port4 使用 BBH_TX4 / BBH_RX4 实例**；但需注意 `BBH_TX0` 与 `BBH_TX4` 的 `rnrcfg1/2` 都非 0（LAN1/2/3 的 TX 入口在 M8 用 **BBH_TX1**？注意 M8 stage3 是否还有其它尾；`rnrcfg1@0x05540555` 对应 TX0 → 可能对应 LAN0/port0 或 CFE 的其它口配置；后续 P2 前需再复核，但**P1 不写**）。

**5) DS schedq（core0+0x1800=0xffff800084201800）**：`schedq[0..7]` 全部 0（160 项全读；`prefetch/enable/bbh_q/rl/qb/quantum` 均 0）。对照 p184（CFE 默认时 `schedq[0]=10 04 04 01…`、`[1]=30 01 01 01…` 等 7 项）→ **本次 M8 stage3 之后 DS 调度表被清空/未写**（M8 `data_path_init` 的 DS 表路径清了，或 CFE 默认表在 xrdp_power_reset 时被清）；**q160 / schedq[0] 目前空闲**（U2/U3 需 P2 时重新编程，参考 q161 在 M8 里的做法；本轮只读不判断语义）。`schedq[8..159]` 未打印（只打 0..7）→ 见 `xfi_probe` 代码（`XFI-PROBE 5)` 循环 0..7）。

**6) MDIO C45 直接读（xfi_probe helper）**：7 条全部 `rc=-5 val=0 cmd_addr=0 cmd_rd=0`（`before: cfg@+0x5404=0x000020c1 cmd@+0x5400=0x10b9ffff data=0xdeaddead`；`after` 同）。**原因**：该 helper 是手写两相轮询（不经过 `lport_mdio45_rd` 的 INT 完成路径）；LPORT 经 `lport_mdio_bus_init` 置于 INTR 模式（`bgw_mdio_mode=INTR`）后，`bgw_mdio_set_and_wait` 用 `wait_for_completion_interruptible_timeout` 等 MDIO DONE 中断，而本 helper 直写 CMD 未走该路径（或 cfg/rearm 后忙碌位/中断掩码语义不同），故返回 `-EIO`。**PHY 状态以 PHY 框架的 `_phy_read_status`（`EXT3:XFI` link=1/5000/full）为准**；P1 起 `xfi_c45_rd` 仅作 stage4 无 lport 初始化时用（见 impl §3.5 #4），后续不再依赖。

**其它 diag 读数**：
- `E6 PDFIFO_PTR q256/q268 raw=00000101 (WR=RD=1)`；`q257/q258=0`；`UPDATE_FIFO_PTR[3]/[8]=0x201` 其余 0；`QM rnr_grp4`（q257, bb=2 task=0 en=1）、`rnr_grp5`（q258, bb=2 task=1）——M8 的 QM 队列组为 q256..258（LAN0/1/2? 见 `M8-lan1-5g-probe.md`）。
- `DIAG tx_path`：`bbh_tx[0..7]` srampd/ddrpd/pddrop/… 全 0；`DQM q256/q257/q258/q267/q268` 有 `ERROR xrdp_drv_dqm_ag.c:366/390 Out of range (-8)`（diag 读 `tokens` 越界字段的已知 benign 错误，非数据面；AG rc 头为 0）。
- `DIAG lport[0..3]`：`no mac_dev handle in this load`（lport_ports=0x10 仅 port4）；`lport[4]` 有 stats（§3.4）。
- `copystate[stage3]`: `feed16 … queued=2023 buff_err=0 gbpm_total=32768 gbpm_avail=27520`；`RX ring0 pkts=24 irqs=12 errs=0`。
- ARL：`arl_learn=0 … tracked=0 learned=0`（未开学习，符合 P1）。

---

## 4. 判读与结论

1. **C 阶段（p184）的根因确认**：CFE 未把 BCM54991L 固件加载成功（`0x8014/0x8009` 超时失败，`0x400d/0x4037=0`），所以 C 阶段 `LPORT_CNTRL=0x210`、`XLMAC4`、`BBH_RX4/TX4` 虽配但无 link；**路线 A** 在 xrdp 树内直接调用 vendor 框架（`lport_init_driver` → `phy_drv_ext3` → `v_load_5499x`）即可完成固件上传 + `_phy_init` + link。
2. **P1 达成**：port4 PHY **Link Up 5 Gbps Full duplex**（对端 5G USB NIC）、**RX 帧已实际到达 core1 ring0**（flow 287 → vport5 → RXQ0、IRQ 36、`lport[4]` RX 计数持续增长）——即 **PHY + XLMAC4 + BBH_RX4 + RNR/QM 的 RX 方向在 port4 上工作**。这是 recon 的「路线 A 最小实现」目标；`netdev/ARP/ICMP/TX` 属 P2（本轮未做）。
3. **重要副作用/约束**：
   - `lport_init_driver` **不可逆**（驱动注释）；本次只带了 `lport_ports=0x10`，port0..3 保持 EGPHY 默认（CFE 的 Port1 LAN4 link 未受影响但本 load 未起 netdev/TX）；P2 必须在 multi-port 下重做（`lport_ports` 含 port1..4 时 `lport_mux_init` 会重写全部 8 口 mux——务必按 impl §3.5 校验）。
   - `phy_driver_init(PHY_TYPE_EXT3)` 只能执行一次/load（Blackfin 复位上电窗口）；P2 复用同一 load 时不要再次 `phy_drivers_init`（当前实现只在 `xrdp_m3_phy_drivers_init` 一次）。
   - 固件上传实际不受 `bgw_lport_phy_init=0` 阻止（`_phy_cfg` 无条件走 `_firmware_load_blackfin`，`bgw_bf_seq=1/order=3` 默认路径 `v_load_5499x`）；`firmware load disabled (A path)` 仅是文案。若 lead 希望「A path 开关」真正生效，需另改 `phy_drv_ext3.c`（本轮未改 driver 库，仅用 `bcm_lport_phys.ko` 现有构建；`port/drivers` 源码未改动）。
   - 本轮 `bcm_lport_phys.ko` 用的是嵌入式（p182/p184 内嵌副本，md5 `b58515e78777…`/`6a97b85c…`），与本轮未重建该模块一致；其 `lport_mdio_bus_init/cfg_rearm`（含 serdes 复位后 rearm 修复）已含在内。
4. **速率**：协商为 **5 Gbps**（对端 USB 5GbE）。XFI 路径与 XLMAC4 的 `MODE=0x40`（10G XGMII 固定）+ `RX_MAX=1522` 正常；是否 2.5G/10G 取决于对端（后续 10G 对端可复测）。
5. **未决项更新**（impl §4）：
   - **U1** ✅：port4 = **BBH_TX4 / BBH_RX4**（rnrcfg2 task=4/ptr 0x3a8；RX4 `viq=0/4`，RX 实测走该实例）。另：BBH_TX0 rnrcfg2 task=8/ptr 0x3ac 亦有配置（疑为 CFE 遗留或其它口；P2 前复核）。
   - **U2/U3**：DS schedq 在本次 stage3 后为空（q160/schedq[0]=0），故 q160 未被占用；P2 需按 M8 对 q161 的方式补写 sched 表（语义仍需对照 CFE `rdd_init.c`）。
   - **U4/U5**：flow 表当前即 `flow287→vport5`（M8 的 port→vport 映射）；TX flow 未测。
   - **U6** ✅：`XRD_MAC_IF_XFI=(13u<<23)` 生效（`meta_id=0x680001e`）。
   - **U7** ✅：`phy_drivers_set()` 后再 `phy_dev_add(EXT3)+phy_driver_init(EXT3)` 正常（EGPHY 已初始化，无冲突；`EXT3 enabled_phys=0x40000000`）。
   - **U8** ✅：`_phy_read_status` 返回 `speed=5000 duplex=full`（驱动打印 `PHY_SPEED_5000`），`xrdp_m3_mac_speed_from_phy` 支持；本轮 `link_cfg=0` 未走 `link_cfg` 验证 `mac_dev_cfg_set`（P2 再验证）。

---

## 5. 下一步（P2 建议，**本轮未做**，等 lead 决定）

1. `config`/netdev：`netdev_mode=1 nd_lport_mask=0x10` + `nd_lport_mask & lport_ports & 0x1e` 校验放行 bit4；`m3lan4` mac/命名、`port_from_vport` 对 vport5 映射 port4（`xrdp_m3_netdev.c:204-210` 已 `vport 1..5 → port-1`，`nd_mac`/`ulid_map` 扩到 port4）；RX 投递从 vport5 到 netdev（当前 `rx_vport` mask 逻辑已按 vport 表）。
2. TX：`xrdp_m3_tx_port_setup_one(4)`：`BBH_TX4`（实例=4）、`qm_q`/`sched`/`bbh_queue_index` 按 C0 映射（`q160`?，cf. CFE B0 swap 与 `schedq` 状态）、`rdd_tx_flow_enable(5)` + TX flow 表、DS `schedq` 重建（q160 项）；`tx_port=4` 或 mask 路径。
3. `phy_init` 触发条件与 link_cfg：port4 用 `link_cfg=1` 时注意 `mac_dev_cfg_set` 不要把 XLMAC4 MODE 改离 10G（impl §3.2 风险 #6）；建议 port4 跳过 cfg_set 或确认 `lport_set_port_configuration` 对 XFI 的 speed=5000 处理。
4. 多口/回归：`lport_ports=0x1f`（或 `0x11`/`0x13`）下确认 LAN4（port1 EGPHY）TFTP/管理口不被 mux 破坏；`lport_init_driver` 每 load 只能一次、`phy_driver_init(EXT3)` 一次。
5. DTS/board.d/自启（P3）：M8 树 board.d `02_network` 与 `99-*` 分支、`m3lan4` 自动入 `lan`；自启参数（`lport_ports` 含 port4、`phy_poll=60` 或 `link_cfg`）。

---

## 6. 日志、脚本与状态

| 文件 | 说明 |
|---|---|
| `port/owrt-test/logs/board-p185-console.log` | 全量串口（139,658 B；含两次 insmod、dmesg 输出、diag、XFI-PROBE） |
| `port/owrt-test/logs/board-p185-serial.log` | 本次冷启原始串口（29,257 B） |
| `port/owrt-test/logs/board-p185-boot.log` | p125_boot 输出（CFE/TFTP/内核启动） |
| `port/owrt-test/logs/board-p185-run1.log` / `board-p185-run2.log` | 第 1 次（phy_poll=100 被拒）与第 2 次（phy_poll=60 成功）的运行输出 |
| `port/owrt-test/logs/board-p185-xfi-probe.txt` | XFI-PROBE/EXT3/link/lport[4] 摘要（158 行） |
| `port/owrt-test/logs/board-p185-boot.py` / `-sh.py` / `-run1.py` / `-run2.py` | 本轮上板/命令脚本 |
| `port/owrt-test/logs/p185-m3-build.log` | 构建日志（`BUILD_RC=0`） |
| `port/owrt-test/k618p185.elf` / `.dtb` | 产物（见 §1 md5） |
| `port/xrdp/xrdp_m3_probe_main.c` | P1 改动（**未 commit**；备份 `/tmp/xrdp_m3_probe_main.c.pre_p185`） |

**板子/环境状态**：全轮仅 1 次冷启；观测完毕后 `hap.py off` → `off->OK`（板断电；192.168.1.254 不通）。未写 eMMC/flash。串口中继 `com7relay` 仍在 Windows 上运行（pid 31272），`/mnt/c/temp/serial.log` 已归档；M9 树未动。

**复现命令**（串口 shell @ p185）：
```sh
echo 7 4 1 7 > /proc/sys/kernel/printk
dmesg -c
insmod /lib/modules/6.18.69/bcm_lport_phys.ko
insmod /lib/modules/6.18.69/xrdp_m3_probe.ko stage=3 enable_writes=1 \
  lport_ports=0x10 phy_init=1 phy_poll=60 phy_poll_interval_ms=100 phy_wait_ms=0 \
  link_cfg=0 netdev_mode=0 diag=1 xfi_probe=1
```
（首条 insmod 的 `stage3` 日志顺序：`LPORT bring-up` → `EXT3 firmware` → `EXT3-CMD` → `PHY poll` → `Link Up 5 Gbps` → `stage3 complete` → `diag` → `XFI-PROBE`; 全程约 143 s。`phy_poll` 合法范围 0..60。）
