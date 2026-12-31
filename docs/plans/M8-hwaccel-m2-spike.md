# M8 硬件加速 M2 spike（p203a / p204 系列）设计与构建记录

日期：2026-12-31
TAG：`p203a`（老化 30s）、`p204`（默认诊断）、`p204e2`（`ffc=1 def_flow_mode=1`）、`p204b0`（E3b A/B 对照，`bridge_iso_map=0`）
基线：p203 工作树（`port/xrdp/xrdp_m3_probe_main.c`，`xrdp_m3_probe.p203.ko`），base ELF = `k618p203.elf`（p203 = p190 base + p198 support + p191 lport + p201 SFP 栈 + M1 学习/老化），DTB = `k618p190/p201.dtb`（sha256 `910816d4…29c5`）。
约束：只改 `port/xrdp/xrdp_m3_probe_main.c`，新增 `port/owrt-test/p204_build.py`、`p203a_overlay/`、`p204_overlay/`、`p204e2_overlay/`、`p204b0_overlay/`、`port/xrdp/xrdp_m3_probe.p204.ko`、`docs/plans/M8-hwaccel-m2-spike.md`；未 commit、未上板、未写 eMMC。

## 1. 参数表

所有新行为默认关闭 / 保持 p203 默认等价。

| 参数 | 类型/范围 | 默认 | 说明 |
|---|---|---|---|
| `ffc` | bool (已有) | 0 | 1 时 stage3 调用 `xrdp_m3_apply_ffc()`：`rdd_full_flow_cache_cfg(1)`，并读回 12 核 `SYS_CONF+0x1b68` byte4 bit7。 |
| `def_flow_mode` | int 0/1 | 0 | 1 时在既有 `def_flow=1` 路径给选中 flow 的 `dctx.forw_mode = rdpa_forwarding_mode_flow`；0 保持原 pkt 模式。 |
| `def_flow_sel` | int 0..319 | 295 | `def_flow_mode=1` 作用对象：295=port0 flow（也可 289/291/293/287）；0=全部 5 条 LAN 默认 flow（实际 `xrdp_m3_flow_maps`）。 |
| `bridge_iso_map` | uint32，默认 0x3f；0 回退 | 0x3f | E3b：写入 bridge/VLAN hash result 的 `port_isolation_map_15_0/23_16/31_24` 与 vport0..5（及 sfp vport0）`egress_isolation_map`；仅作用于 bridge hash 结果与 vport map，`egress_isolation_en` 不动。设为 0 恢复 p203 全 0 map 行为。 |
| `e3_vport` | int 0..63 | 2 | `m2_natc add` 缺省固定五元组的入口 vport（2=LAN1；对应 `vport_cfg[2]`）。 |
| `arl_age_sec` | int 0 或 1..86400 (已有) | 300 | p203a overlay 设为 30，用于板测老化；p204 系仍 300。 |
| `arl_learn` | bool (已有) | 0 | p203/p204 overlay 均设 1。 |

overlay 实际参数行：

- `p204_overlay`：p203 行 + `bridge_iso_map=0x3f def_flow_mode=0 ffc=0`
- `p204e2_overlay`：p203 行 + `bridge_iso_map=0x3f ffc=1 def_flow_mode=1 def_flow_sel=295`
- `p204b0_overlay`：p203 行 + `bridge_iso_map=0 def_flow_mode=0 ffc=0`
- `p203a_overlay`：p203 行 + `arl_age_sec=30 bridge_iso_map=0 def_flow_mode=0 ffc=0`

> 注意：p203a 现在使用与 p204 相同的 `xrdp_m3_probe.p204.ko`（包含 `arl_dump` 读回），但 overlay 显式关闭 M2/E3b（`bridge_iso_map=0 def_flow_mode=0 ffc=0`），因此功能上等价于 p203 + ARL 运行时读回；**没有改动已有 `k618p203.elf` / `p203.ko` / `p203_overlay`**。

## 2. 实现改动（`port/xrdp/xrdp_m3_probe_main.c`）

行号以当前文件为准（后续小改动可能 ±几行）：

1. **版本与 marker**：`:105` `XRD_M3_VERSION "m3-2026-12-31-p204"`；`:12235` `xrdp_m3_probe_init()` 最早 `pr_info("xrdp_m3: %s loaded")`；`:12315` 长 loaded 追加 `def_flow_mode/def_flow_sel/bridge_iso_map/e3_vport`；`:12438` dp3b loaded 保留；`:12442` 新增独立短行 `xrdp_m3: m2 loaded def_flow_mode=... version=...`。
2. **参数声明**：`:219-224` `def_flow_mode/def_flow_sel`；`:391-398` `bridge_iso_map/e3_vport`；`ffc` 原 `:281` 保留。
3. **E1 ffc 读回与 flow 上下文 dump**：
   - `xrdp_m3_apply_ffc()` `:11747`：调用 GPL `rdd_full_flow_cache_cfg(1)`（模块内已链接，void）；随后逐核 `ioremap(base + 0x1b68)` 读回 byte4 bit7；若 bit7 未置位则 fallback 直接写 `byte4|<0x80` 再读回（`grc=1`，因为符号已链接）；打印 `ffc core4..15 ... rb=... full_flow_cache=... fallback=...`。调用点 `:11975` 仍只在 `if (ffc)` 下。
   - debugfs `m2_fc`（`:2616` `xrdp_m3_m2_fc_cfg_off`）：打印参数、12 核 `+0x1b68` byte4/byte5 读回；`RX_FLOW_CONTEXT_DDR_ADDR` 读回改为宏 `RDD_RX_FLOW_CONTEXT_DDR_ADDR_ADDRESS_ARR[4]`（实际 offset **0x1a90**，core4 基址 `0x82400000`，hi/lo）；`:2657` 打印 `dctx[295/289/291/293/287]` 16B raw、`byte1_bit0`、`struct_fb`（`flow_based_forward`）；`:2693` trap reason 计数（复用现有 `xrdp_m3_reason_cnt[]`，打印 total、`flow(r2)`、`unknown_sa(r16)`、`ip_flow_miss(r41)` 及非零项）。原 `diag` 里已有 reason 统计则复用同一数组。
4. **E2 default flow 切 flow 模式**：
   - `xrdp_m3_init_flow_vport()` `:5212` 的 `def_flow=1` 循环（`:5259`）新增 `flow_mode_apply = (def_flow_mode==1) && (def_flow_sel==0 || def_flow_sel==m->flow_index)`；仅命中时设置 `dctx.forw_mode = rdpa_forwarding_mode_flow`（枚举来自 `rdpa_types.h`），不命中保持原行为。
   - 保留原 `ctx_index=i`（每 flow 不同 rule，legacy p203 行为）；after dump 打印 `raw16/byte1_bit0/struct_fb`；新增 info 行带 `flow_mode_apply/forw_mode`。
5. **E3 NATC 单条写/读/删诊断**（默认只读，显式写才动表；模块内已定义 `rdd_ip_class_key_entry_compose`/`rdd_ip_class_result_entry_compose`/`drv_natc_*`，无新增 unresolved 依赖）：
   - `xrdp_m3_m2_e3_compose()` `:2745`：构造 `rdpa_ip_flow_key_t`（IPv4、UDP prot=17、src/dst、sport/dport、vport），调 `rdd_ip_class_key_entry_compose`；结果用 `rdd_ip_class_result_entry_compose`，`to_lan=0`、`actions_vector` 含 `rdpa_fc_action_forward`、`fwd_action=0`、`tx_flow=0`/`phy_egress_port` 占位（先按头文件合法值，实验阶段后续按板测调整）。
   - `xrdp_m3_m2_natc_do_add()` `:2845`：`drv_natc_key_result_entry_add(1,key,res,&idx)`（table 1 = `rdpa_ip_class` US tuple 表；`g_natc_tbls_num<=1` 报 ENODEV）。
   - `xrdp_m3_m2_natc_read_state()` `:2778`：`drv_natc_tbl_ctrl_get(1,&tc)`、`ag_drv_natc_ctrl_status_get(&cs)`（只读 control/hit 位）；若已 added：`drv_natc_key_entry_get(1,idx,&valid,key)`、`drv_natc_result_entry_get(1,idx,res)`、`drv_natc_entry_counters_get(1,idx,&hit,&bytes)`、`drv_natc_key_idx_get(1,key,&hash_idx,&entry_idx)`（未 added 时），打印 `idx/valid/key16 raw/result64 raw/counters/control_raw`。
   - `xrdp_m3_m2_natc_do_del()` `:2879`：`drv_natc_entry_delete(1, idx, 1)`（gen-src `rdp_drv_natc.c:582` 对应删除 API；第三参数是 lock_req=1；`BDMF_ERR_PARM` 表示已不存在）。注意 SDK 中没有名为 `drv_natc_key_result_entry_del` 的接口，正确对应为 `drv_natc_entry_delete`。
   - debugfs `m2_natc` `:2940`：`add`（无参固定 10.0.0.1:12345→10.0.0.2:54321, vport=`e3_vport`；或 5 参 `vport src_ip dst_ip sport dport`）、`get`/`status`（仅打印到 dmesg 并触发读回状态 `m2_natc state...`，读文件本身每次都做只读状态 dump）、`del`、`counters`；非法参数返回 `-EINVAL`。
6. **E3b bridge isolation map**：
   - `xrdp_m3_add_vport_bridge_hash()` `:3654`：`result.port_isolation_map_15_0/23_16/31_24 = bridge_iso_map`（`:3682-3684`）；日志 `bridge hash add ... iso=%#x` / modify 也带 `iso=`。
   - `xrdp_m3_init_flow_vport()` `:5334`：对 `xrdp_m3_vports[]` 中每个 vport 调 `rdd_ag_processing_vport_cfg_table_egress_isolation_map_set(vport, bridge_iso_map)`（`egress_isolation_en` 原值不动）；`:5356` 若 `sfp_dp` 对 vport0 补同样设置；`xrdp_m3_dump_vport_cfg()` 打印 `egress_isolation_en/egress_isolation_map`。
   - `rdd_lan_vid_entry_cfg` 经查为 `port/xrdp/gen-src/rdd/rdd_stubs.h:71` 的 static inline no-op stub（返回 0，未实现），所以**未调用**，也未加 `lan_vid_mask` 参数；未知 DA 泛洪是否受 `bridge_iso_map` 影响由 E3b 板测验证。
7. **运行时 ARL 读回（交付前补充）**：
   - 新 debugfs `arl_dump`（0444，只读，`diag=0` 也可用）：`:3287-3316` read/fops，`:3318` init 创建；`:3933 xrdp_m3_arl_format()` 在 `g_arl_mtx` 下扫描 ARL：首行 cfg（`arl_add_mac/.../arl_learn/learn(learned/fail/skip/moved)/extra/mcast_fwd/keep/add_fail/del_err/static_n/static_kept/arl_age_sec/age(ticks/kept/removed/errors)/geom...`），随后最多 64 条 `ARL[n] rel= abs= mac= vid= ext=xx/xx/xx da_fwd= vport= sa_act= aging= age_rc= static=`，末行 `ARL dump summary: valid=.../... shown=...`。读取 16KB 缓冲；**不改 aging**（只调用 `drv_hash_get_aging`）。
   - 用途：p203a 老化实验中直接验证 `age(ticks/kept/removed/errors)`、每条 aging 位与 `static` 保护标志；也可核对冷启继承的 p202 静态 ARL 项（idx 696/236/20 等）是否在 tick=2 被删除。
8. **debugfs 列表**：`/sys/kernel/debug/xrdp_m3/{arl_dump(ro),m2_fc(ro),m2_natc(rw),m9_tx_fpm(ro),m9_tx_test(wo)}`；debugfs init 在 stage3/4/5 且 netdev_mode 时创建（:12680/12702/12720）。

## 3. 调试命令与用法

```sh
mount -t debugfs none /sys/kernel/debug 2>/dev/null || true
cat /sys/kernel/debug/xrdp_m3/arl_dump            # ARL 全表摘要 + 前 64 项（aging/static）
cat /sys/kernel/debug/xrdp_m3/m2_fc              # E1 ffc 读回 + DDR addr + dctx raw + reason 计数
cat /sys/kernel/debug/xrdp_m3/m2_natc            # E3 状态/表项读回（只读，不写表）
echo add > /sys/kernel/debug/xrdp_m3/m2_natc      # 写固定 UDP 五元组（table1 US）
echo "add 2 192.168.1.100 192.168.1.200 12345 54321" > /sys/kernel/debug/xrdp_m3/m2_natc
echo get > /sys/kernel/debug/xrdp_m3/m2_natc      # 触发只读状态 dump 到 dmesg
echo counters > /sys/kernel/debug/xrdp_m3/m2_natc # 读取 hit/bytes 计数
echo del > /sys/kernel/debug/xrdp_m3/m2_natc      # 删除已 add 的项
cat /proc/kmsg | grep -E "xrdp_m3: m2_|xrdp-m3: ARL"   # 或 dmesg
```

注意：`m2_natc` 的写命令 `get` 仅同步打印“状态已读”日志（`m2_natc cmd=get`），详细读回在 `cat` 该文件；`add` 的 IP 参数为点分十进制；sport/dport 0..65535。`m2_fc`、`m2_natc` 的读操作都会拿 `xrdp_m3_m2_lock`；`arl_dump` 拿 `g_arl_mtx`，与学习/老化/静态写入串行。

## 4. 板测步骤与期望输出

前置：TAG 镜像放入 `/mnt/c/tftproot`；冷启后串口或 `dmesg` 应能看到 `xrdp_m3: m3-2026-12-31-p204 loaded`（早于所有解析/诊断），以及 `dp3b loaded`、`m2 loaded` 短行；`diag=0` 时 debugfs 仍存在。

### E1（ffc=1 读回）
用 `p204e2`（`ffc=1`）：
1. `dmesg | grep -E "m3-2026-12-31-p204 loaded|m2 loaded|ffc:"`
2. 期望：`ffc: rdd_full_flow_cache_cfg(1) called`；12 条 `ffc core4..15 ... full_flow_cache=1`；若某核 bit7=0，应有 `fallback=1` 且 `rb` 显示已置位。`m2 loaded ... ffc=1 ffc_core4_rb=0x..` 的 bit7 应为 1。
3. `cat m2_fc`：首段 `ffc_param=1`；`RX_FLOW_CONTEXT_DDR_ADDR core4@0x...1a90: hi=... lo=...`（hi/lo 非 0）；`m2_fc dctx[295] raw16=... byte1_bit0=...`。

### E2（def_flow_mode=1）
用 `p204e2`：
1. `dmesg | grep "def_flow flow="`：应包含 `flow=295 ... flow_mode_apply=1 forw_mode=1`（如果 `def_flow_sel=295`）；非目标 flow（289/291/293/287）`flow_mode_apply=0 forw_mode=0` 或原值。
2. `cat m2_fc`：`m2_fc cfg: ... def_flow_mode=1 def_flow_sel=295`；`dctx[295] ... struct_fb=1`（前后对照 `p204` 默认 `def_flow_mode=0` 的 `struct_fb=0`；注意 `byte1_bit0` 是 DDR raw 端序，与 `struct_fb` 可能不同，二者都记录）。
3. 发未知目的 IP 单播流后对比 `m2_reason` 的 `flow(r2)` 计数与 `unknown_sa(r16)` 变化；目标：观察 flow 模式是否把流量导向 flow-based trap（reason 2）/上下文中的 `flow_based_forward` 是否被硬件采用（若 struct_fb=1 但 reason 仍为 16/17，需结合 E3 继续分析）。

### E3（NATC 单条）
1. 默认 `p204`：`cat m2_fc` 记基线 reason；`dmesg | grep -E "NATC|natc"` 应无新增；`cat m2_natc` 应显示 `g_natc_tbls_num=`、`tbl[1] ctrl...`、`NATC ctrl_status...`（只读）。
2. `echo add > m2_natc`：期望 `m2_natc add: ... rc=0 idx=<n>`，结果 `key16=...`、`res16=...`；`cat m2_natc` 应显示 `added=1 idx=<n>`、`key_get_rc=0 valid=1 res_get_rc=0 counters_rc=0 hit=0 bytes=0`。
3. 命中测试：从 LAN1(vport2) 发 UDP `10.0.0.1:12345 -> 10.0.0.2:54321`（视板侧网络接口/IP 调整 add 五元组）后，`echo counters > m2_natc` 期望 `hit` 增加；`m2_fc` 中 `natc hit bit`/reason 变化（`ip_flow_miss(r41)` 是否下降）。若计数为 0，则记录在板测结果中（可能需要修正入口 vport / `to_lan` / 五元组 IP 字节序 / 表项类型）。
4. `echo del > m2_natc`：期望 `rc=0`；再 `cat` 应显示 `added=0`（或 `valid=0`）；再次 `del` 应显示 `BDMF_ERR_PARM` 语义（已不存在）。
5. 缺 NATC 表场景：若 `g_natc_tbls_num<=1`，`add` 日志报 `NATC table 1 unavailable` 并返回 `-ENODEV`（不应 panic）。

### E4（reason/计数与 ARL 读回；p203a / p204）
- p203a（`arl_age_sec=30`）：冷启后立即 `cat arl_dump`，记录初始 `valid` 及已知项（例如 `mac=... vid=0/..` 与 board 观察的 idx 696/236/20 是否保留）；等待 ≥35s 看 `dmesg | grep "arl_age:"`：
  - 第一次 tick：`age(ticks=1 ... kept=<N> removed=0 errors=0)`；`arl_dump` 中这些项 `aging=1`、`static=0`（若未配置 pinned）。
  - 第二次 tick：`age(ticks=2 ... removed=<N>)`；`arl_dump` 中旧项消失/valid 减少。若配置了 `arl_add_mac/arl_add_extra/mcast_fwd`，对应 `static=1` 项应 `static_kept` 不删。
- `p204` 默认（`arl_age_sec=300`）：同样读 `arl_dump` 验证 `static_n` 与 `keep` 列表；`m2_fc` 的 reason 计数检查 `unknown_sa(r16)`/`unknown_da(r17)`/`flow(r2)`/`ip_flow_miss(r41)`。
- 注意 `xrdp_m3_arl_format` 只读 aging 寄存器，不修改 aging 位，不影响老化测试。

### E5（E3b 跨 vport 静态 ARL FWD；p204 vs p204b0）
1. 用既有 `arl_add_extra`（如 `00:e0:1a:5c:24:a6:0:2:0:0;...` 及对端 DA 项）按 p188d2 方法配置静态 ARL；冷启看 `bridge hash add ... iso=0x3f` 与 vport `after` dump `egress_isolation_map=0x3f`。
2. 跨口 ping：if20↔if27、if14↔if20、if12→if20；目标：**p204** 入口 RX 不增、目的 netdev 收到帧（硬件 FWD）；对照 **p204b0**（`bridge_iso_map=0`）应复现“目的 pktmon=0、入口 RX 增（trap）”。同时观察未知 DA 泛洪是否正常（`bridge_iso_map` 可能影响 flooding 过滤）。
3. 若 `iso=0x3f` 仍 trap，检查 `vport_cfg` `after` dump 的 `egress_isolation_en` 是否 0（本次遵循 stock `bridge_set_fw_elig_ex` 只写 map、未改 en；若需 en=1 作为后续候选），并把 `bridge hash ctx ... ext/int` 抓下来分析 `ext_ctx[3..5]/int_ctx[2]`。

## 5. 构建与产物

### 编译
```sh
KDIR=immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69
TC=immortalwrt/staging_dir/toolchain-aarch64_cortex-a53_gcc-15.3.0_musl
STG=immortalwrt/staging_dir/target-aarch64_cortex-a53_musl
PATH=$TC/bin:$PATH make -C $KDIR M=$PWD/port/xrdp MO=$PWD/port/xrdp/m3-build-p204 \
  XRDP_BUILD_M3=1 ARCH=arm64 CROSS_COMPILE=aarch64-openwrt-linux-musl- STAGING_DIR=$STG modules
$TC/bin/aarch64-openwrt-linux-musl-strip --strip-debug \
  -o port/xrdp/xrdp_m3_probe.p204.ko port/xrdp/m3-build-p204/xrdp_m3_probe.ko
python3 port/owrt-test/p204_build.py
```
- `BUILD_RC=0`；`port/xrdp/xrdp_m3_probe_main.c` / `xrdp_m3_netdev.c` / `xrdp_m3_sfp_dp.c` **0 error / 0 warning**；build.log 仅既有 vendor 头 2 条 warning（`bdmf_system_common.h:254 ignored-qualifiers`、`access_macros.h:570 FIELD_GET redefined`）。`nm -u` 154 项（p203 的 153 项 + 新增 16KB kzalloc 的 `__kmalloc_large_noprof`，均为内核符号；模块内已含 NATC/HASH 实现，无新增未解析的 vendor API）。
- 静态/反汇编校验：`rdd_full_flow_cache_cfg`、`rdd_ip_class_key_entry_compose`、`rdd_ip_class_result_entry_compose`、`drv_natc_key_result_entry_add`、`drv_natc_key_entry_get`、`drv_natc_result_entry_get`、`drv_natc_entry_counters_get`、`drv_natc_key_idx_get`、`drv_natc_entry_delete`、`drv_hash_set_aging` 均在 ko 内定义或被直接 `bl` 调用；`xrdp_m3_dbg_arl_fops` 在 `.rodata`（`xrdp_m3_arl_format` 被内联进 `xrdp_m3_dbg_arl_read`）。

### 产物（最终版，已拷 `/mnt/c/tftproot/`）

| 文件 | 大小 | md5 | sha256 | slack |
|---|---:|---|---|---:|
| `xrdp_m3_probe.p204.ko`（stripped） | 1,738,184 B | `eab6638c0df5f9fd1a4ce2ddda2a33b5` | `5c1cce7573f8118c0cf42e9a0ac370bd1bfb59a79bfe24326e99af1db0b9b737` | — |
| `k618p203a.elf` | 43,425,800 B | `deef6167d0632bb7467e7dd65f4955ab` | `f065c6d0b1ed999924378605cffde95e4fb8898223ebbe2e8c2ea03810f0d977` | 2,725,892 |
| `k618p204.elf` | 43,425,800 B | `2774171d4a169695b0cb8a1661eac40b` | `4552f1cedbb9937ec25628bd0003679c0a60631cbc035816462d689af7313174` | 2,725,892 |
| `k618p204e2.elf` | 43,425,800 B | `180742d650bca0838e80a964ffd0d00f` | `ec929330af575a60fd464889335dc0f306b794b89ed949e00be67b414d427b60` | 2,725,892 |
| `k618p204b0.elf` | 43,425,800 B | `4bcb082da3cd2fd7e42a755e0ade897f` | `d4dd7680e93fb2d47ce96ee2fb7d948132e37d6d51fa6a599975e83a0a336e38` | 2,725,892 |
| `k618p203a.dtb` / `k618p204*.dtb` | 7,661 B | `3e9ecab17c3cfdecfec12f151f0342bc` | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` | — |

repack 细节（base `k618p203.elf` 43,425,800 B，entries=801/real=800；raw=28,832,780 padded=28,833,280 slack=2,737,156）：
- 各产物 entries=801、real=800，仅替换 `lib/modules/6.18.69/xrdp_m3_probe.ko` 和/或 `etc/modules.d/60-xrdp-m3`；其余条目（p198 `bcm_support_probe.ko`、p191 `bcm_lport_phys.ko`、`02_network` 等）raw-identical。
- 回读校验嵌入 ko sha256 = `5c1cce75…b737`、overlay 内容逐字节一致、dtb sha 一致；`p204_build.py` 拒绝覆盖已有输出并在构建前后校验 base/ko sha。

## 6. 风险与回退

1. **E1 ffc 读回**：`xrdp_m3_apply_ffc` 读回 12 核 `SYS_CONF+0x1b68` byte4 bit7；旧直接写路径保留为 fallback（若 GPL helper 未置位）。若 `rdd_full_flow_cache_cfg` 在 B0 上行为与预期不同（例如只改 core4），日志会逐核显示 `rb`；`m2_fc` 可复看。
2. **E2**：仅在 `def_flow=1` 且内存表已映射时生效；`def_flow_sel=295` 对应 port0 flow（`256+39`）。`forw_mode` 枚举与上下文 raw 端序按当前头文件；`byte1_bit0` 与 `struct_fb` 可能因 SWAPBYTES 表示不同，判读以两者对照为准。修改未触碰 `ctx_index`/rule 分配（保持 p203 行为）。
3. **E3 NATC**：表 1 的 `tbl_control_t`/`rdd_ip_class_*_compose` 为固定五元组 US 项，`to_lan=0`、`fwd_action=0`、`tx_flow=0`/`phy_egress_port` 占位；若流未命中，优先检查：入口 vport 是否与 `e3_vport`/实际 LAN1 vport 一致、IP 字节序（compose 原样取 `addr.ipv4`，当前缺省用 host 端序 0x0a000001 = 10.0.0.1）、表 1 是否对应 US tuple（`tuple_lkp_us_tbl=1`）、以及 NATC enable/control 位。删除使用 `drv_natc_entry_delete(1, idx, 1)`；若 `idx` 不存在返回 `BDMF_ERR_PARM`，日志标明。
4. **E3b**：`bridge_iso_map` 默认 0x3f；只写 `port_isolation_map_*`/`egress_isolation_map`，未改 `egress_isolation_en`。stock 在 `rdpa_vlan_ex.c` 还把 `port_fw_elig` 参与 hash `ext_ctx[3..5]/int_ctx[2]`；若跨 vport 静态 FWD 仍未生效，优先检查 `vport_cfg after` 的 en 位与 hash `ctx` raw。`rdd_lan_vid_entry_cfg` 是 no-op stub，未调用；泛洪/未知 DA 行为需 p204 vs p204b0 对照确认。
5. **p203a 用 p204 ko**：为加入 `arl_dump`，p203a 复用 p204 ko，但参数强制 M2/E3b 关闭；若需要严格 p203 二进制做对照，可另用原 `k618p203.elf`（未改动）。
6. **老化依赖硬件 lookup 清 aging**：p203 已提示；本次 `arl_dump` 只读，不改变 aging。p203a（30s）可观察冷启保留的旧项 aging 初始值（0 或 1）在第一/第二轮 tick 的行为：若首轮已 `removed`，说明既存项 aging=1；若首轮 `kept`、第二轮 `removed`，符合“先写 1 再删”设计。
7. **debugfs 缓冲**：`arl_dump` 16KB（前 64 项）足以覆盖典型 ARL 表；若表内有效项 >64，summary 仍给出真实 `valid` 总数，完整全表可看 `diag=1` 的 `DIAG ARL[..]`（或后续加大/分页）。
8. **未上板/未验证**：本次只做编译、符号/反汇编静态检查、`p204_build.py` 回读校验；所有 E1–E5 期望输出均待 board-b1 实测确认。未 commit、未写 eMMC。
