# M8 WiFi 离线准备报告（W1/W2、GBPM E1、ADB 只读检查）

日期：2026-12-26。执行者：wifi-prep（只读准备，未上板、未构建、未部署）。
范围：`docs/plans/M8-PLAN.md` §4/§5、`docs/plans/M8-wan-wifi.md`、`port/wifi/`、`immortalwrt/files/etc/wifi/*.conf`、`port/owrt-test/wifi-userland/verify.sh`、p65/p140 镜像与日志、Windows adb 只读检查。
约束：未修改 `immortalwrt/files/`、现有源码或系统文件；未占板、未切 HA、未执行测速、未改手机设置。草稿仅在 `port/wifi/m8-drafts/`。

置信度标记：**[高]**=直接读文件/哈希/计数；**[中]**=代码推断或单一历史采样外推；**[低]**=未实测、需板测确认。

---

## 0. 关键结论（先看）

1. **[高] p140 ELF 不含 `dhd.ko`、`gbpmdiag.ko`**；p65 ELF 含 `dhd.ko`+`gbpmdiag.ko` 但不含 `xrdp_m3_probe.ko`。`M8-COEX`（`M8-PLAN.md:114,136`）写“用 p140 ELF + insmod 组合即可，先确认 p140 镜像内含 dhd.ko”——**该前提不成立**。且 p140 剩余容量约 68–69 KiB，p65 仅约 156 B，无法直接追加 6,402,416 B 的 dhd+gbpmdiag 或 6,422,800 B 的 xrdp；E1 必须先做一个“删非必要条目/换入 dhd+xrdp”的专用 ELF（§4.3）。
2. **[高] 现有 4 份模板没有任何 `ieee80211n/ac/ax`、`ht_capab`、`vht_capab` 或 `vht_oper_chwidth/center`**；open 模板 `wmm_enabled=0`，WPA2 模板虽 `wmm_enabled=1` 但仍无 HT/VHT。结果：2.4G 只能 802.11g 20 MHz，5G 只能 802.11a 20 MHz（`hostapd-5g.conf:1` 注释自己写明 20MHz 802.11a）。这是 W2 的主要缺口（§1）。
3. **[高] W2 推荐默认：2.4G `ieee80211n=1`+`wmm_enabled=1`+`ht_capab=[SHORT-GI-20]`（HT20，保守）；5G `ieee80211n=1`+`ieee80211ac=1`+HT40+/VHT80（`vht_oper_chwidth=1`，中心 42/155）+`vht_capab=[SHORT-GI-80]`+`wmm_enabled=1`。** `ieee80211ax=1`/HE 一律条件化：只有板测证明 dhd+firmware 向 nl80211 上报 HE 才加。
4. **[高] 代码修正：xrdp `feed_entries=16384` 实际占 16384 个 GBPM buffer，不是计划写的 16383。** 原因：`rdp_cpu_ring` 预填 16383 个时缓冲缓存 32 个按批申请，第 512 次回填再申请 32 个，共 512×32=16384；缓存中最后剩 1 个。GBPM 分配以 32 为批量、失败返回 0（全无），不是“只差一个 buffer”。因此 E1 计算必须按 16384/8192/4096 计（§4.2）。
5. **[高] verify.sh PASS=243 可保持 243**：模板段每个 open 模板 19 PASS、每个 WPA2 模板 26 PASS，共 90；新增字段不增加 PASS 项，“所有 key 在 hostapd strings 中”是每模板 1 项（§2）。但集成时必须同步更新 `immortalwrt/files` 与 `port/owrt-test/wifi-userland/root` 两处并重算 `MD5SUMS`，否则 PASS 会掉。
6. **[高] Windows adb 就绪**：`adb devices` 见 `54548837	device`（版本 1.0.41 / 36.0.0-13206524）。仅做只读检查，未测速、未改手机（§5）。
7. **[高] 板端前置**：W1/W2 用 p65 ELF（sha256 `ab7bdef3…61ae`）；host↔board L2/L3 在 p65 已知未通（`M8-PLAN.md:179`，p65 记录 host ping 板 100% loss），所以基线采用“板当 HTTP 服务器、手机 curl 板”的路径，不能假设 host 能 SSH 板或 push 文件；板端通过串口（`/home/enthlinn/bgw-cfe/work/m1-netboot/ser.py`；`bgw320-board` 技能）操作，手机通过 Windows adb。

---

## 1. hostapd 模板逐条核对与 W2 配置

### 1.1 现状证据（原始模板）

| 文件 | 当前内容要点（file:line） | 缺失/问题 |
|---|---|---|
| `immortalwrt/files/etc/wifi/hostapd-2g.conf` | L1 注释 2.4G ch6；L3-8 `interface=wl0, driver=nl80211, ctrl_interface=/var/run/hostapd, ssid=bgwtest, hw_mode=g, channel=6`；L9 `wmm_enabled=0`；L10-12 `macaddr_acl=0, auth_algs=1, ignore_broadcast_ssid=0`；L13 `country_code=US` | 无 `ieee80211n`/`ht_capab`；`wmm_enabled=0` → 802.11g 20MHz legacy + 无 WMM 聚合 |
| `immortalwrt/files/etc/wifi/hostapd-5g.conf` | L1 注释“channel 36, 20MHz 802.11a”；L3-7 `interface, driver, ctrl_interface, ssid, hw_mode=a, channel=36`；L8 `wmm_enabled=0`；L9-12 ACL/auth/ignore/country | 无 `ieee80211n/ac`、HT/VHT、80MHz；`wmm_enabled=0` → 802.11a 20MHz |
| `immortalwrt/files/etc/wifi/hostapd-wpa2.conf` | L2-8 `interface, driver, ctrl_interface, ssid, hw_mode=g, channel=6, wmm_enabled=1`；L9-11 ACL/auth/ignore；L12-15 `wpa=2, wpa_passphrase=bgwtest1234, wpa_key_mgmt=WPA-PSK, rsn_pairwise=CCMP`；L16 `country_code=US` | WMM 已开，但无 `ieee80211n=1`/`ht_capab` → 仍是 802.11g 20MHz（WPA2 加密但不能 11n 速率） |
| `immortalwrt/files/etc/wifi/hostapd-5g-wpa2.conf` | L2-8 `interface, driver, ctrl_interface, ssid, hw_mode=a, channel=36, wmm_enabled=1`；L9-16 WPA2 字段 + country | 无 `ieee80211ac/vht_capab/vht_oper_chwidth/center`，也无 `ieee80211n` → 802.11a 20MHz WPA2 |

补充证据：
- `hostapd` 为 aarch64 原生 `hostapd 2.10-devel`（模板注释 L2；`chmod`/ELF 见 `port/owrt-test/wifi-userland/verify.sh:6-11`），`strings -a` 确认它认识 `ieee80211n`、`ieee80211ac`、`ieee80211ax`、`ht_capab=`、`vht_capab`、`vht_oper_chwidth`、`vht_oper_centr_freq_seg0_idx`、`he_oper_chwidth`、`he_oper_centr_freq_seg0_idx`、`wmm_enabled`，并含 `[HT40+]`、`[HT40-]`、`[SHORT-GI-20]`、`[SHORT-GI-40]`、`[SHORT-GI-80]`、`[RXLDPC]` 等 token；**没有 `ieee80211be`**。
- `start-wifi.sh:223` 的模式映射：无密码 `-m 2g`→`hostapd-2g.conf`、`-m 5g`→`hostapd-5g.conf`；有密码 `-m 2g`→`hostapd-wpa2.conf`、`-m 5g`→`hostapd-5g-wpa2.conf`；`-c FILE` 强制用指定模板（L256-262 只重写 `interface=`，L256-262/L? 的 `-s`/`-p`/`-C` 分别重写 ssid/passphrase/channel；`-C` **不重写** VHT/HE center index）。
- 基线日志：`port/owrt-test/logs/p65-perf-summary.txt` 与 `p65-perf-wl1.txt`/`p65-perf-wl2.txt` 使用原始模板（p65 AP 全开，wl0 ch36 open? 实际 p65 用 `-p bgwtest1234` 起 WPA2；见 §3.1），所以 p65 的 176.10/203.23/220.37 和 108.82/183.35 是**未开 HT/VHT** 的基线；W2 应在此基线上提升，不能把基线值当作 W2 已达标。

### 1.2 字段级：当前缺失 → W2 推荐与依据

下表“依据”均给出主机侧可核对位置；草案逐行位置见 `port/wifi/m8-drafts/`。

| 字段 | 2G open / WPA2 | 5G open / WPA2 | 作用与依据 |
|---|---|---|---|
| `wmm_enabled=1` | 必须改（open 现为 0；WPA2 已 1） | 必须为 1（两份现均已是 1，然仍无 VHT） | 802.11n/ac 的 A-MPDU/聚合、VHT 要求 WMM；open 模板 L9/L8 `wmm_enabled=0` 是低速率关键原因之一。`verify.sh:199` 将 `wmm_enabled` 列为必需 key，值为 1 不影响 PASS 计数 |
| `ieee80211n=1` | 必加（两份） | 必加（两份；VHT 以 HT 为基础） | 启用 HT 能力；hostapd binary 含 key；2G 不开此项则只有 11g；5G 只开 ac 而不开 n 不完整（hostapd 文档/常见配置均同时 `ieee80211n=1`+`ieee80211ac=1`） |
| `ht_capab` | 推荐 `[SHORT-GI-20]`；HT40 作为可选条件项 | 推荐 `[HT40+][SHORT-GI-20][SHORT-GI-40]` | hostapd 实际解析 `ht_capab=`（strings 定位）；`[SHORT-GI-20/40]`、`[HT40+]` 在 binary strings 中存在。5G ch36→40、ch149→153 是合法 40MHz 配对；2G ch6 的 HT40+ 需次级信道/监管允许，先不默认开 |
| `ieee80211ac=1` | 不加 | 必加（两份） | 仅 5GHz VHT；2.4GHz 不支持 VHT，放到 2G 会被 hostapd 拒绝/报错 |
| `vht_oper_chwidth=1` | 不适用 | 必加（对应 80MHz） | hostapd 配置项，binary 含该 key；`1`=80MHz（`0`=20/40，`2`=160，160 会跨 DFS，W2 暂不用） |
| `vht_oper_centr_freq_seg0_idx` | 不适用 | ch36→`42`；ch149→`155` | VHT80 中心信道索引：ch36-48 中心 42，ch149-161 中心 155；必须与 `channel` 匹配，否则 hostapd 报“center channel not in range/HT40 not in 80MHz”。`-C 149` 只改 channel，不自动改此值（§1.4） |
| `vht_capab` | 不适用 | 推荐 `[SHORT-GI-80]`（最小集） | binary 含 `vht_capab` 与 `[SHORT-GI-80]`；先只开 80MHz short GI，避免 driver 不认识的 LDPC/beamforming token 导致 AP 启不来；`[RXLDPC]` 在 binary 有但列为可选，需 dhd 支持 |
| `country_code=US` | 保留（L13/L16） | 保留（L12/L16） | 原有字段；US 下 ch36/ch149 均非 DFS；`verify.sh:229-230` 校验 `[A-Z][A-Z]`。不新增 `ieee80211d=1`（需 nl80211 reg 行为确认，原模板未用） |
| `wpa*`（WPA2） | 保留 `wpa=2/pass/key_mgmt/rsn_pairwise` | 保留 | `verify.sh:231-239` 校验；open 模板不得出现 `^wpa=`（L241） |
| `ieee80211ax=1` + HE | **默认不加，条件化** | **默认不加，条件化** | `M8-wan-wifi.md:26`：仅当 radio/firmware 支持 HE/6G 才加 `ieee80211ax=1` + `he_*`（18 字段语境）；binary 虽含 `ieee80211ax`、`he_oper_chwidth`、`he_oper_centr_freq_seg0_idx`，但本次无板端 dhd 能力证据。若加：5G 用 `he_oper_chwidth=1`+`he_oper_centr_freq_seg0_idx=42`（ch149 则 155），2G 需另行确认 HE20/HE40 参数 |
| `require_ht`/`require_vht` | 不加 | 不加 | 强制只允许 11n/ac 客户端；W1/W2 未要求排除 legacy，保持兼容；若只想锁高速客户端可另开测试变量 |
| `ieee80211d=1` / `ieee80211h=1` | 不加 | 不加 | 非 W2 必需；`ieee80211d` 涉及 reg 设置，dhd 能力未测；`ieee80211h` 是 DFS，ch36/149 不需要 |
| 160MHz（`vht_oper_chwidth=2`） | — | 不加 | US 80+80/160 需跨 DFS，且计划未要求；列为 W8/later |
| 6GHz | — | 不支持/不在范围 | 无 6G 模板与校验；`verify.sh` 只认 hw_mode g/a、channel 1..14/5G 列表；不添加 |

**HE 条件探测建议（W2 第一步，不是默认启用的前提）**：`port/wifi/m8-drafts/` 默认关闭 HE；上板后先看 `hostapd -dd` 启动日志/`dmesg` 是否出现 HE/`ieee80211ax` 被接受、`wl` 或 nl80211 查询是否报告 HE 能力（具体工具以板端镜像为准；本次离线未假设 `iw` 存在）。若支持，把条件注释替换为 `ieee80211ax=1` + `he_*` 两行并重跑 W2；若不支持或 AP 启不来，保持默认草案。

### 1.3 草案文件（4 份 canonical + 2 份 ch149 测试变体）

- `port/wifi/m8-drafts/hostapd-2g.conf:8-10`：`ieee80211n=1`、`wmm_enabled=1`、`ht_capab=[SHORT-GI-20]`
- `port/wifi/m8-drafts/hostapd-wpa2.conf:8-10`：同上；L14-17 保留 WPA2
- `port/wifi/m8-drafts/hostapd-5g.conf:8-16`：`ieee80211n=1`、`ieee80211ac=1`、HT40+/short GI、`vht_oper_chwidth=1`、center 42、`vht_capab=[SHORT-GI-80]`、`wmm_enabled=1`
- `port/wifi/m8-drafts/hostapd-5g-wpa2.conf:8-16`：同上 + L20-23 WPA2
- `port/wifi/m8-drafts/alt-ch149/hostapd-5g.conf`、`.../hostapd-5g-wpa2.conf`：`channel=149`、`vht_oper_centr_freq_seg0_idx=155`，专供 W2 在 wl1 上对照 p65 的 ch149 基线；**不并入 canonical 名称**。

所有草案对 `hostapd` binary 的 key 预检（`strings -a ... | grep -Fq`）通过；按 `verify.sh:198-247` 的语法/必需 key 规则模拟为 0 条非法行。完整用法、MD5 与回退见 `port/wifi/m8-drafts/README.md`。

### 1.4 一个必须提前说的集成坑：`-C 149` 与 VHT80 中心索引

`start-wifi.sh:256-262` 的 `-C` 只替换 `channel=`，不替换 `vht_oper_centr_freq_seg0_idx=`。因此：
- 若 canonical `hostapd-5g-wpa2.conf` 写 ch36/center42（草案默认），在 p65 上执行 `start-wifi.sh -i wl1 -m 5g -p ... -C 149` 会把 channel 改 149 但 center 仍 42 → **非法 80MHz 配置，hostapd 可能拒绝启动或退回 20MHz**。
- W2 测试 wl1 ch149 必须用 `-c /tmp/.../alt-ch149/hostapd-5g-wpa2.conf`（无需再加 `-C`）；测试 wl0 ch36 用 canonical `-c`。
- 长期方案（W3/W4 代码任务）：`start-wifi.sh` 按 `-C`/最终 channel 自动计算 `vht_oper_centr_freq_seg0_idx`（和 HE center），或按频道部署多份 5G 模板；在未改脚本前不要用 `-C 149` 配合 VHT80 模板。

---

## 2. `verify.sh` 的 PASS=243 语义与更新方法

### 2.1 校验对象与 PASS 计数

`port/owrt-test/wifi-userland/verify.sh`：
- L9-17：默认 `ROOT="$BASE/root"`、`IW_FILES=/home/enthlinn/BGW320/immortalwrt/files`、`KCONFIG/ROOTFS/BUSYBOX_CONFIG` 只读引用；`pass/fail/warn` 累加计数器 L19-22，L342-347 打印 `PASS/FAIL/WARN` 与结果。
- §5 模板段 L198-248：对 4 个文件 `etc/wifi/hostapd-2g.conf`、`hostapd-5g.conf`、`hostapd-wpa2.conf`、`hostapd-5g-wpa2.conf` 逐个检查：
  1. 每行去空白后跳过空行和 `#` 注释（L203-205）；非注释行必须匹配 `^[A-Za-z0-9_]+=.*$`（L206），每文件 1 PASS；
  2. 必需 key 11 项：`interface driver ctrl_interface ssid hw_mode channel wmm_enabled macaddr_acl auth_algs ignore_broadcast_ssid country_code`（L199, L209-211），每 key 1 PASS；
  3. `interface` ∈ wl0/wl1/wl2（L212-213）、`driver=nl80211`（L214-215）、`ssid` 长度 1..32（L216-217）、`hw_mode` 为 g/a 且 channel 在对应合法列表（2.4G 1..14；5G 36/40/44/48/52/56/60/64/100/104/108/112/116/120/124/128/132/136/140/144/149/153/157/161/165，L218-228）、`country_code` 两位大写（L229-230）；
  4. WPA2 模板：`wpa wpa_passphrase wpa_key_mgmt rsn_pairwise` 4 项存在（L232-234）、`wpa=2`（L235）、pass 8..63（L236-237）、`wpa_key_mgmt` 含 `WPA-PSK`（L238）、`rsn_pairwise` 含 `CCMP`（L239）；open 模板必须无 `^wpa=`（L241）；
  5. **所有 key 在 hostapd binary 中**（L243-247）：用 `sed -n 's/^\([A-Za-z0-9_]*\)=.*/\1/p'` 抽取模板所有非注释 key，排序去重，对每个 key 执行 `strings -a "$HOSTAPD" | grep -Fq "$key"`；**整组只给 1 个 PASS**（缺失则 1 FAIL 并列出 missing）。
  - 所以 open 模板固定 19 PASS（1 syntax + 11 required + 1 iface + 1 driver + 1 ssid + 1 hw/ch + 1 country + 1 open-no-wpa + 1 keys-in-binary = 19）；WPA2 模板 26 PASS（19 的 open 检查换成 8 项 WPA2 + 1 个 keys 检查 = 26）。4 份模板共 38+52=90 PASS。
- §8 overlay L303-328：遍历 `$ROOT` 全部文件（18 个，含 root/etc/wifi 四份与 root/usr/sbin 等），若 `$IW_FILES/$rel` 存在且 `cmp` 不同 → `fail "immortalwrt/files/$rel exists and differs from overlay"`；相同数达到 n 时给“integrated” PASS，部分集成只给一个“no conflicts” PASS。**只改 immortalwrt/files 不改 root，或只改 root 不改 files，都会 conflict → FAIL；两边都改且字节一致时 PASS 数不变。**
- §9 MD5SUMS L330-340：在 `$BASE` 下 `md5sum -c MD5SUMS`（21 项：root 下 18 文件 + `src/wltool.c`、`src/wpa_cli_min.c`、`verify.sh`），全过给 1 PASS；任一项不匹配给 1 FAIL。当前 `MD5SUMS` 中 4 份模板为 `root/etc/wifi/...`（见 `port/owrt-test/wifi-userland/MD5SUMS`）。
- 其余固定检查（ELF/依赖/wrapper/busybox/kernel compat 等）当前总 PASS=243、FAIL=0、WARN=0。

### 2.2 W2 改动后的预期 PASS

- **语法、必需 key 不变，只有“模板 key 集合”扩大**：hostapd binary 已含拟新增的 6 个 key（`ieee80211n`、`ieee80211ac`、`ht_capab`、`vht_capab`、`vht_oper_chwidth`、`vht_oper_centr_freq_seg0_idx`），且这些 key 都是非注释行；每文件仍只占“all config keys present”1 PASS，因此模板段仍 90，**集成正确时总 PASS 应仍为 243，FAIL=0，WARN=0**。
- 若新增了 binary 不认识的 key（例如把 `he_su_beamformer` 等未在 binary strings 找到的字段加入非注释行，或拼写错）→ 对应模板 all-keys FAIL，PASS 降为 242 或更少；若加 `wpa=` 到 open 模板 → FAIL；若 `vht_oper_chwidth` 值不合法不一定是 verify 检查项（它只查 key 在 binary 字符串中存在，不查值），所以 **verify PASS=243 不等于 hostapd 运行配置正确**，仍必须上板看 AP-ENABLED。
- **当前准备阶段**：未改 `root`/`immortalwrt/files`/`MD5SUMS`，verify 仍应 PASS=243；草案目录不是它扫描的 overlay，不会影响 PASS。W3/W4 集成步骤见 README；合并后重跑 `bash port/owrt-test/wifi-userland/verify.sh` 必须看到 `PASS=243 FAIL=0 WARN=0`。

### 2.3 MD5 更新（供集成任务使用；本次不执行）

草案 canonical 文件 MD5（`md5sum` 实测）：

```text
d7211c40acb396cedfd5611f1002a511  port/wifi/m8-drafts/hostapd-2g.conf
f7d57e944b28b12c1d68c38a7c73a8da  port/wifi/m8-drafts/hostapd-5g.conf
75a0875383f08fb0bc7c3b0dbf5cf6d5  port/wifi/m8-drafts/hostapd-5g-wpa2.conf
c557691e1bcd5af69b49bbb840058164  port/wifi/m8-drafts/hostapd-wpa2.conf
```

集成时复制到 `immortalwrt/files/etc/wifi/` 与 `port/owrt-test/wifi-userland/root/etc/wifi/` 后，在 `port/owrt-test/wifi-userland/` 重算 `md5sum root/etc/wifi/hostapd-*.conf` 并替换 `MD5SUMS` 四行；改动草案内容必须重算。alt-ch149 不放入 canonical（否则 §8 会多出文件/破坏 overlay 规则）。

---

## 3. W1 / W2 板端执行手册（精确步骤、阈值、回退）

### 3.0 共同前置与证据口径（W1、W2 都先过）

**硬件/系统前置**
1. 板已在 p65（或等价）6.18 镜像：`k618p65.elf` sha256 `ab7bdef3…61ae`（`/mnt/c/tftproot` 与 `port/owrt-test/` 均同）；**不要**用 p140（无 dhd，见 §4）。冷启按既有 `bgw320-tftp-boot` 技能/流程，每轮测速前 HA 断电 10s 再上电（保持“冷启一次一测”，避免 dhd/xrdp 状态污染）。W1/W2 **不需要 xrdp**。
2. 板端串口 shell 就绪（`/home/enthlinn/bgw-cfe/work/m1-netboot/ser.py`，默认 `/dev/ttyUSB0`；示例：`python3 .../ser.py read 0.5`，`ser.py send $'cmd\r'`）。W1/W2 全程从串口操作板；若 `board-ssh.sh` 能通（p65 下 host↔board L2/L3 已知未通，`M8-PLAN.md:179`）才可用其 `put/get`，否则走串口 base64（与 p65 日志同法，见 `port/owrt-test/logs/p65perf-fetch-srv.txt`）。
3. dhd/wl 已起：`lsmod | grep -E 'dhd|gbpm'`；p65 启动后 dhd 可能未自动加载，需按 p65 日志执行 `insmod /lib/modules/6.18.69/dhd.ko iface_name=wl dhd_mac_base=20:78:52:c9:7d:37`（`port/owrt-test/logs/p65perf-dhd-load.txt:3`），等 ~15s；`ip -o link | grep wl` 应见 wl0/wl1/wl2；`dmesg | grep -E 'Register interface|PCIE-MSI|Oops|panic|timeout|dhd_databuf'` 无异常。**禁止 rmmod** dhd/wl/hnd/emf/igs/rdpa*/bcm_enet/pktflow/pktrunner/bcmbrfp/bdmf/bcm_bpm/bcm_pondrv/bcmvlan（`bgw320-board` 技能铁律）。
4. 板 br-lan 地址 192.168.1.1/24 且 AP 入 br-lan：`ip -4 addr show dev br-lan` 应见 `192.168.1.1/24`（p65 基线如此；若缺失只做 `ip addr add 192.168.1.1/24 dev br-lan` 并记录，不改其他网络）；`brctl show`/`bridge link` 确认 wl0/1/2 在 br-lan。
5. AP 状态：`start-wifi.sh -i wl0 ... start` 等；确认 `hostapd_cli -i wlX status` 为 `state=ENABLED`（或 `start-wifi.sh` 自己打印 `AP-ENABLED`，见 `start-wifi.sh:285-301`）。新 AP 启动前先 `start-wifi.sh -i wlX stop`（L331），只操作 wl，不卸载模块。
6. 手机：Windows adb 就绪 `54548837`（§5）；测试前 `svc wifi disable; sleep 2; svc wifi enable`，清除旧关联；`cmd wifi connect-network bgwtest wpa2 bgwtest1234 -b <锁定BSSID>`；连接后及每次测速前后用 `dumpsys wifi`/`cmd wifi status` 确认 BSSID、频率、Link speed、RSSI、`Thermal Status: 0`。BSSID 固定：wl0 `20:78:52:c9:7d:39`、wl1 `...:3d`、wl2 `...:41`（p65 基线）。手机不要用 `--max-time` 做主要下载（技能规则：截断连接会低估，基线 10s/20s 的 max-time 值仅作历史对照）。
7. 板端服务器：把 `port/owrt-test/p65perf-srv`（源码 `p65perf-srv.c`；sha256 `98ff32df…1dd`）放到板 `/tmp/p65perf-srv`，`chmod +x`；`/tmp/p65perf-srv 8080 >/tmp/srv.log 2>&1 &`（GET 512MiB 零流，每连接 fork）；上传 sink：`/tmp/p65perf-srv 9090 sink >/tmp/sink.log 2>&1 &`。验证 `netstat -ltn | grep -E '8080|9090'` 且手机能 curl 到 8080。
8. 传 `p65perf-bench.sh` 到手机 `/data/local/tmp/` 或按下面脚本；手机 `/system/bin/curl` 存在（技能）；不要用宿主 WSL 的 adb。

**测速统一口径**

- 单流 DL：跑 **3 次整文件 512MiB** 顺序下载（每次约 20–25s，合计约 60s；不用 `--max-time`，避免截断低估）；按 3 次总字节/总时间算加权，同时记录每次 `speed_download/size_download/time_total`。
- 4 并发 DL：4 条 `curl` 各下载整文件 512MiB（后台并发、`wait`）；4 条都完成（约 60–90s，总时长 ≥60s；若在 ~200Mbps 聚合计约 80s）；按 `4×536870912 / max(time_i)` 或总字节/总耗时算聚合，并记录每流。**不要**把 20s `--max-time` 基线值当 W2 提升后的直接比较；W1/W2 主口径是整文件，另可选做一次与 p65 相同的 `--max-time 10/20` 作为“基线同法”参考并标注方法差异。
- UL：sink 是无限流，`curl -s --max-time 60 -H 'Expect:' -T /dev/zero -o /dev/null -w "%{speed_upload} %{size_upload} %{time_total}\n" http://192.168.1.1:9090/up`，退出码 28 是预期（超时），不算失败；单流与 4 并发各 60s 记录 `size_upload/60` 和 `speed_upload`。
- 稳定性：手机 `ping -c 60 -i 1 192.168.1.1`（或板端 ping 手机/板端并行），要求 0% loss；板端 `dmesg` 中 `oops|panic|Call Trace|dhd.*fail|timeout` 计数 0；测速前后 `/proc/interrupts | grep -E '96:|97:|98:|BRCM-PCI-MSI'` 记录 MSI 增量（96/97/98 分别 wl0/wl1/wl2；基线见 `p65-perf-wl1.txt`）；板端 CPU 用 `top -b -n1` 或 `/proc/stat` 采样（若 top 不支持 `-b` 则用 `cat /proc/stat` 两次取差，报告工具限制）；`wl -i wlX status` 记录 rate/RCPI（若板端 `wl` wrapper 支持；不假设不存在的字段）。
- 每轮测速前后手机 BSSID 校验必须相同；若漫游/掉线/热降频（Thermal Status≠0），该轮作废并记录，不算通过。

### 3.1 W1：wl0 ch36 基线吞吐（p65 原模板；不依赖 xrdp）

**目的**：补齐 p65 尚未单独测的 wl0（ch36）DL/UL 单流+4 并发 60s 数据，作为 W2 对照。`M8-PLAN.md:113`、`M8-wan-wifi.md:25`。

**板端步骤（串口 shell；冷启后）**

```sh
# 1) 前置检查
lsmod | grep -E 'dhd|gbpm'
ip -o link | grep -E 'wl0|wl1|wl2'
ip -4 addr show dev br-lan
cat /proc/interrupts | grep -E 'BRCM-PCI-MSI|96:|97:|98:'
dmesg | grep -E 'Oops|panic|Call Trace|dhd.*fail|timeout' | tail -20

# 2) 若 dhd 未加载（p65 手工加载命令）
# insmod /lib/modules/6.18.69/dhd.ko iface_name=wl dhd_mac_base=20:78:52:c9:7d:37
# sleep 15; ip -o link | grep wl

# 3) 用原模板拉起三 AP（与 p65 基线一致；wl0 ch36 WPA2=bgwtest1234）
start-wifi.sh -i wl0 stop; start-wifi.sh -i wl0 -m 5g -p bgwtest1234 -b br-lan start
start-wifi.sh -i wl1 stop; start-wifi.sh -i wl1 -m 5g -p bgwtest1234 -C 149 -b br-lan start
start-wifi.sh -i wl2 stop; start-wifi.sh -i wl2 -m 2g -p bgwtest1234 -b br-lan start
hostapd_cli -i wl0 status | grep -E 'state=|channel=|bssid='
hostapd_cli -i wl1 status | grep -E 'state=|channel='
hostapd_cli -i wl2 status | grep -E 'state=|channel='

# 4) 布服务器（从主机经串口/base64 或可用通道传入 /tmp/p65perf-srv；同 p65 日志）
chmod +x /tmp/p65perf-srv
/tmp/p65perf-srv 8080 >/tmp/srv.log 2>&1 &
/tmp/p65perf-srv 9090 sink >/tmp/sink.log 2>&1 &
netstat -ltn | grep -E '8080|9090'
```

**手机（Windows adb，经 WSL 调用）**

```powershell
$adb='C:\Program Files\i4AirPlayer\adb\adb.exe'
& $adb devices
& $adb shell "svc wifi disable; sleep 2; svc wifi enable"
& $adb shell "cmd wifi connect-network bgwtest wpa2 bgwtest1234 -b 20:78:52:c9:7d:39"
& $adb shell "dumpsys wifi | grep -E 'SSID:|BSSID:|Frequency:|Link speed|RSSI' | head"
& $adb shell "dumpsys thermalservice | grep -o 'Thermal Status: [0-9]*'"
```

手机端脚本（可 `adb push` 到 `/data/local/tmp/w1.sh`，或 `sh -c` 内联）：

```sh
URL=http://192.168.1.1:8080/x
# 单流 3 次整文件 ≈60s
for r in 1 2 3; do /system/bin/curl -s -o /dev/null -w "%{speed_download} %{size_download} %{time_total}\n" "$URL"; sleep 2; done
# 4 并发整文件
for i in 1 2 3 4; do /system/bin/curl -s -o /dev/null -w "%{speed_download} %{size_download} %{time_total}\n" "$URL" > /data/local/tmp/w1_$i.out & done
wait; cat /data/local/tmp/w1_*.out
# 4 并发上传 60s（rc=28 预期）
for i in 1 2 3 4; do (/system/bin/curl -s --max-time 60 -H 'Expect:' -T /dev/zero -o /dev/null -w "%{speed_upload} %{size_upload} %{time_total}\n" http://192.168.1.1:9090/up > /data/local/tmp/w1u_$i.out) & done
wait; cat /data/local/tmp/w1u_*.out
# BSSID/热状态前后核对；ping 60s
/system/bin/ping -c 60 -i 1 192.168.1.1
```

**记录与 W1 判据**
- 记录 wl0 单流 DL、4 并发 DL、上传（单/4并发）、BSSID 前后、频率 5180、Link speed、RSSI、Thermal Status、板 CPU、MSI 增量、dmesg 异常、ping loss。
- **执行通过（必要条件）**：锁定 BSSID 全程为 `20:78:52:c9:7d:39`、Thermal Status=0、ping 0% loss、dmesg oops/panic/timeout=0、AP `state=ENABLED`；否则先排查网络/热/加载，不进入 W2。
- **性能判据**：计划未给 W1 硬数值门限（`M8-wan-wifi.md:25` 要求记录并给出对照表）；建议操作门限：单流 DL ≥100 Mbps 且 4 并发 DL ≥150 Mbps（明显低于 p65 wl1 176/203 说明 ch36 wl0 有问题，先暂停 W2）；把 wl0 与 wl1 `176.10/203.23/220.37` 和 wl2 `108.82/183.35`（注意 wl2 是 2.4G）并列；wl0 ch36 理论上应接近 wl1 5G 水平。若只有 20–50 Mbps，先检查 `hostapd_cli status` 是否 802.11a 20MHz、手机 link speed、信道干扰，不要直接改模板。

### 3.2 W2：模板调优验证

**前提**：W1 已完成；把 `port/wifi/m8-drafts/` 的 4+2 个文件经串口/base64（或可用 `board-ssh put`）放到板 `/tmp/m8-drafts/`（**不写 `/etc/wifi`**，避免覆盖原模板；测试用 `-c` 指定）。保持 p65/原 dhd，不加载 xrdp。

**板端步骤**

```sh
# 0) 先核对草案完整：ls /tmp/m8-drafts; head -3 /tmp/m8-drafts/hostapd-5g-wpa2.conf
# 1) 停止现有 AP（只 stop wl，不卸载模块）
start-wifi.sh -i wl0 stop; start-wifi.sh -i wl1 stop; start-wifi.sh -i wl2 stop
# 2) wl0 ch36 用 canonical；wl1 ch149 必须用 alt-ch149（center=155）；wl2 用 2G canonical
start-wifi.sh -i wl0 -c /tmp/m8-drafts/hostapd-5g-wpa2.conf -b br-lan start
start-wifi.sh -i wl1 -c /tmp/m8-drafts/alt-ch149/hostapd-5g-wpa2.conf -b br-lan start
start-wifi.sh -i wl2 -c /tmp/m8-drafts/hostapd-wpa2.conf -b br-lan start
# 3) 必须看到三 AP 均 ENABLED；open 测试可另起/替换成 hostapd-5g.conf、hostapd-2g.conf（一次只留一套，避免同接口冲突）
hostapd_cli -i wl0 status | grep -E 'state=|channel=|bssid='
hostapd_cli -i wl1 status | grep -E 'state=|channel=|bssid='
hostapd_cli -i wl2 status | grep -E 'state=|channel=|bssid='
# 若 AP 未 ENABLED：记录 hostapd 报错/ dmesg（尤其 vht_capab/token），按 README 回退阶梯处理，不要反复热重载
# 4) 服务器保持 /tmp/p65perf-srv 8080 与 9090 sink；dmesg 清屏前先存旧日志
dmesg -c >/tmp/w2-dmesg0.txt  # 记录 baseline 后可清，注意保留异常证据
```

**测试顺序与手机命令**
1. **wl1 ch149 WPA2**（主判据之一，对照 p65 wl1 203.23）：手机锁 `20:78:52:c9:7d:3d`，先 `dumpsys wifi` 确认 BSSID/5745MHz；跑 4 并发整文件 DL（≥60s 口径）与单流/上传，记录 Link speed（若 VHT80 生效应明显高于 802.11a 20MHz 的 ~54/108 档）、per-stream、聚合、MSI。
2. **wl2 ch6 WPA2**（另一主判据，对照 p65 wl2 108.82）：锁 `...:41`，确认 2437MHz，跑单流+4并发 DL/UL。
3. **wl0 ch36 WPA2**：锁 `...:39`，确认 5180MHz；与 W1 同法记录，作为对照（Draft 预期 ≥W1）。
4. **open 模板验证**：分别用 `-c /tmp/m8-drafts/hostapd-5g.conf`（ch36）/`hostapd-2g.conf`（ch6）/`alt-ch149/hostapd-5g.conf` 起 AP，确认 `state=ENABLED`、手机可关联（若手机 `cmd wifi connect-network bgwtest open` 语法按设备支持；不确定时至少确认 hostapd AP-ENABLED 与无 driver 错误），记录是否 11a/11g→11n/ac；open 定量指标作补充，不替代 WPA2 主判据。
5. **每个目标测速前后**：`dumpsys wifi` BSSID/频率、Thermal Status=0；板端 `dmesg` 0 oops/panic/timeout，`dhd_databuf` 无错，`/proc/interrupts` 96/97/98 有增长；测完保存日志。

**W2 通过判据（对应 `M8-PLAN.md:113`、`M8-wan-wifi.md:26`）**

硬条件：
- 三 AP（以及 open 验证组合）`hostapd_cli status` 为 `state=ENABLED`；`start-wifi.sh` 无启动失败；
- 手机锁定目标 BSSID 不掉线/不漫游，Thermal Status=0；
- 板端 `dmesg` 0 oops/panic/timeout，dhd/GBPM 无 alloc 失败（p65 未载 xrdp，GBPM 正常）；
- 性能：**wl1 4 并发 DL 聚合 ≥203.23 Mbps（p65 基线 203.23）或 wl2 4 并发 DL 聚合 ≥108.82 Mbps（p65 基线 108.82）**，至少一个成立；两者都测并记录。单流/上传不显著低于 p65 对应基线（建议不低于基线 90%），且 4 流无明显单流饿死（per-stream 最小流不劣于基线对应最小流；p65 wl1 最小 24.8 Mbps、wl2 最小 13.2 Mbps）。“重传/低速率不恶化”以 driver/hostapd 可见计数与 Link speed、throughput 稳定性、dmesg 为准；若镜像不暴露 retry 计数，明确写“不可观测”，不伪造结论。
- 若做 verify 集成验证（W3/W4 阶段）：`verify.sh` 必须 `PASS=243 FAIL=0 WARN=0`；本次准备阶段不执行集成，故不能声称已测。

**失败处理/回退**
- AP 不启用：先看 hostapd 输出/`dmesg`；按 5G：去掉 `vht_capab` → 去 `ieee80211ac/vht_*` 留 HT40 → 仅 `ieee80211n=1` HT20（20/40）；2G：去 `[SHORT-GI-20]` → 去 `ieee80211n` 原模板；每次修改后重新 `start-wifi.sh -i wlX -c ... start`，不要 rmmod dhd。
- 若手机能连但速率不升：核对实际 link speed/信道宽度（hostapd status 与手机 dumpsys），确认 `wmm_enabled=1`、`ieee80211ac=1`、HT40+/center 匹配；16384 feed 不存在（本阶段无 xrdp）；记录是否只有 20MHz 回退。
- 任一严重异常（oops/panic/AP 起不来/无法恢复）：`start-wifi.sh -i wlX stop`，用原模板路径重启；仍不行则 HA 冷启（p65 冷启后符号/模块恢复原状；不放 /etc 持久化）。原模板仍在镜像 `/etc/wifi`，测试只改 `/tmp` 与运行时，**无持久回退成本**。

---

## 4. GBPM / COEX E1 前置核查

### 4.1 镜像与构建产物事实（p140 是否含 dhd）

**[高] 结论：`/mnt/c/tftproot/k618p140.elf`（与本地 `port/owrt-test/k618p140.elf` 同 sha256 `e7ff4c91…be16d2`，43,425,800 B）不含 `dhd.ko` 与 `gbpmdiag.ko`。** 证据：

- 用 `port/owrt-test/repack_m3.py` 的 `load_payload()`/`parse_cpio()` 解析 p140（795 entries，raw 31,501,372 B）：
  - 无 `lib/modules/6.18.69/dhd.ko`、无 `gbpmdiag.ko`、无 `rdpa_gpl_probe.ko`；
  - 有 `xrdp_m3_probe.ko` 6,422,800 B、`bcm_support_probe.ko`、`bdmf_probe.ko`、`bcm_lport_phys.ko`、`bcm_enet_probe.ko`、`rdpa_core_probe.ko`、`rtecdc.bin` 1,957,473 B、`nvram-unit0/1/2.txt` 等；
  - `/etc/modules.d/40-bcm6858-drivers` 内容仅 `bcm_support_probe`、`bdmf_probe`（29 B）；无 dhd 自动加载。
- p140 来源：`port/owrt-test/logs/p140-repack.txt:2-10`：base `k618p138.elf`（sha `34564069…5368`），removed `xrdp_m3_probe.ko`（6,394,464）与 `rdpa_gpl_probe.ko`（88,936），new `entries=795 raw=31,501,372 padded=31,501,824`，`capacity=31,570,436 used=31,501,824 slack=68,612`。p137/p138/p129 repack 日志显示它们在此前已移除 `gbpmdiag.ko`；p140 本身没有 dhd；p65 有 dhd+gbpmdiag（p65 ELF entries：dhd 6,357,776、gbpmdiag 44,640、rdpa_gpl 88,936、xrdp 无）。
- 源码/构建产物：
  - `immortalwrt/build_dir/target-aarch64_cortex-a53_musl/root-bcm6858/lib/modules/6.18.69/` 有 `dhd.ko` 与 `gbpmdiag.ko`（各时间戳 Dec 15），`immortalwrt/files/lib/modules/6.18.69/` 有两者（Dec 22 20:01）；`staging_dir/.../root-bcm6858/lib/modules/6.18.69/` **没有** dhd/gbpmdiag；p140 的 p140-repack 输出基座来自该无 dhd 的 rootfs 变体。
  - `/mnt/c/tftproot/k618p65.elf` 与 `port/owrt-test/k618p65.elf` 同 sha `ab7bdef3…61ae`，含 dhd+gbpmdiag 但无 xrdp；`p65perf-dhd-load.txt:3` 显示 p65 启动后手工 `insmod dhd.ko`，所以“p65 开机 dhd 已自动加载”也不是事实；W1/W2 前置需手工加载（§3.0）。
- 结论：`M8-PLAN.md:114` 的“用 p140 ELF + insmod 组合即可，先确认 p140 镜像内含 dhd.ko”**不能按原文执行**；E1 既不能在 p140 上 `insmod dhd`，也不能在 p65 上 `insmod xrdp`（p65 无 xrdp）。需要新 ELF，且受容量硬约束（§4.3）。

### 4.2 GBPM 计数模型与 16383→16384 修正

**池子**（`port/support/bcm_gbpm.c:24-26, 220-225, 234-272, 284-289, 314-334`）：
- `GBPM_MAX_MEMSIZE=64 KiB`、`GBPM_MAX_BUFFERS=32768`、`GBPM_MEM_PERCENT=10`；`BCM_PKTBUF_SIZE=2368`；池按 `totalram*10/100` 分配，`bufs_per_mem=(64KiB - L1_CACHE_BYTES)/2368=27`，`max_chunks≈1214`；启动日志 `bcm_gbpm: 32768 buffers x 2368 bytes (1214 chunks)`（`port/owrt-test/logs/p95b-boot-tool.txt:45`）。**总池上限 32768 个 buffer**。
- `gbpm_alloc_mult_buf(num)` 批量申请；批量底层失败时返回 0/GBPM_ERROR，不是部分成功（`bdmf_system.h:169-187` 的 CE 分配：`gbpm_alloc_mult_buf` 返回 0 → 该批分配失败；代码语义来自本地源码/反汇编整理，见 `port/xrdp/analysis/p140-accounting.md`）。

**xrdp feed ring（默认 16384、回退 8192/4096/2048/1024）**：
- `port/xrdp/xrdp_m3_probe_main.c:232` 参数 `feed_entries=16384`；L2866-2941 `xrdp_m3_create_feed_ring()` 候选取 `[feed_entries,8192,4096,2048,1024]`，调用 `rdp_cpu_ring_create_ring_ex(M3_FEED_RING, rdpa_ring_feed, entries, ..., 2368, NULL)`；成功日志 L2931 `xrdp_m3: feed ring id=%u chosen_entries=%u ...`；失败回退日志 L2937/2940。
- **实际占用量**：`rdp_cpu_ring_buffers_init`（`port/xrdp/gen-src/rdp_subsystem/rdp_cpu_ring_inline.h:589-636`）对 feed ring 预填 `num_of_entries-1` 个 descriptor，每个调用 `rdp_databuf_alloc`；`rdp_databuf_alloc`（`rdp_cpu_ring.c:1193-1214`）先弹本地 cache，cache 空则 `bdmf_sysb_databuf_alloc(&buff_cache, MAX_BUFS_IN_CACHE=32, 0)` 一次申请 32 个 GBPM buffer。`16383` 次分配 = `ceil(16383/32)=512` 批 = **16384 个 buffer**，最后 1 个留在 `buff_cache`。因此：

  | 请求 `feed_entries` | 预填 descriptor | 批次数 | **GBPM 实际占用** | 计划旧表述 |
  |---:|---:|---:|---:|---|
  | 16384 | 16383 | 512 | **16384** | 旧文写 16383（少 1） |
  | 8192 | 8191 | 256 | **8192** | 8191 |
  | 4096 | 4095 | 128 | **4096** | 4095 |
  | 2048 | 2047 | 64 | **2048** | 2047 |
  | 1024 | 1023 | 32 | **1024** | 1023 |

  证据文件：`port/xrdp/xrdp_m3_probe_main.c:2866-2941`；`port/xrdp/gen-src/rdp_subsystem/rdp_cpu_ring.c:1193-1214`（databuf alloc/cache）与 `:413-448`（delete/释放）；`rdp_cpu_ring_inline.h:589-636`。**[高]**（代码路径直接推断；p140/p141 日志 `chosen_entries=16384` 也说明 16384 是实际候选，未按 16383 记）。
  - 影响：feed=16384 不是“32768 中占 16383 留 16385”，而是“占 16384”；且在 dhd 已占 ~16384 时，160 个“余量”并不存在。`M8-wan-wifi.md:50` 与 `M8-PLAN.md:20,122,133` 的 16383 应全部改为 **16384**；E1 的判据与容量计算按 16384 修正。

**dhd 占用**：
- `port/wifi/hnd17-src/glue/dhd_nbuff.c:1105-1127`：`dhd_databuf_alloc` 先从本地 cache 取；空则 `gbpm_alloc_mult_buf(DHD_DATABUF_CACHE_MAXBUFS=128, cache)`（L1117），失败返回/报错；`dhd_nbuff.h:432` 缓存 128；`dhd_msgbuf.c:122` `RXBUFPOST_THRESHOLD 64`，L3662-3668 计算 max_rxbufpost，L3821-3823 提交 rxbuf。`bdmf_system.h:169-187` CE 侧同样按批失败。
- 历史 p55 在 10% 池（32768）下 `gbpmdiag total=32768 avail=16384`（`docs/plans/M8-wan-wifi.md:49`、`SOURCE-PREP` p55 段），说明 dhd（叠加当时 enet/引导占用）之后约剩一半；**dhd 单独精确占用量尚未测**，`~16384` 只是 [中] 估计。E1 的 (a) 组就是为了把 dhd 单载与 enet/rdpa 基线分开。

### 4.3 E1 镜像方案（容量约束；本次不构建）

p140 parser raw=31,501,372 / capacity=31,570,436 → 剩余 69,064 B（repack 日志按 padded 计 slack 68,612 B，差为 padding）；p65 raw=31,570,280 → 剩余 **156 B**。因此：

- **p140 直接加 dhd+gbpmdiag**：需 +6,402,416 B，缺 ~6,333,352 B → 拒绝；
- **p65 直接加 xrdp**：需 +6,422,800 B，缺 ~6,422,644 B → 拒绝。

可行方向（任选其一，属于下一步构建/治理决定，本准备不执行）：

**方案 A（E1 推荐：从 p140 做 lean 镜像，保留 xrdp，换入 dhd+gbpmdiag）**  
p140 已有 xrdp 6,422,800 B；删除非 E1 必需项可释放：

| 删除项（p140 内） | 大小（B） |
|---|---:|
| `usr/lib/libcrypto.so.3` | 4,969,440 |
| `usr/lib/libssl.so.3` | 1,095,460 |
| `opt/wifi/native/bin/hostapd` | 514,281 |
| `opt/wifi/native/bin/wpa_supplicant` | 473,337 |
| `opt/wifi/native/bin/hostapd_cli` | 45,155 |
| `usr/sbin/dropbear` | 238,787 |
| **合计释放** | **7,336,460** |

加上现有 slack 69,064 B = 7,405,524 B 可用；加入 `dhd.ko`（6,357,776）+ `gbpmdiag.ko`（44,640）= 6,402,416 B 后仍余约 **1,003,108 B**。保留 `rdpa_core`、`bcm_enet`、`bdmf`、`bcm_support`、`bcm_lport_phys`、固件/nvram/wifi 配置；E1 只用串口 shell，不需要 SSH/AP 用户态（删除 hostapd/dropbear 不影响 E1；但启动脚本若引用它们需确认）。`modules.d` 保持 `bcm_support_probe`+`bdmf_probe`，dhd 手工 `insmod`（与 p65 一致）。风险：`libcrypto` 被 `apk` 等工具链接，E1 不使用这些工具；若 boot 脚本调用需实测；需用 `repack_m3.py` 的 `--remove-entry`/`--dest-entry` 生成新 TAG 镜像（如 p148/p155），不改 p140。

**方案 B（E3/启动顺序对照：从 p65 做 lean 镜像，保留 dhd+gbpmdiag+enet+rdpa 自动加载，换入 xrdp）**  
从 p65 删除同样 7,336,460 B 的非必要用户态/加密库，加入 xrdp 6,422,800 B；p65 现有 slack 156 B → 仍余约 913,816 B。保留 p65 的 `modules.d` 自动加载 enet/rdpa/lport/bdmf/bcm_support，可直接覆盖 `M8-wan-wifi.md:68` E3 的“带 `bcm_enet_probe`/`rdpa_core_probe` 自动加载”对照；但无 hostapd/dropbear，不用于 W1/W2 AP/E4 压测（E4 需另外的 AP 镜像或后续把 xrdp 与 wifi 用户态放进更大基座）。

**方案 C（若必须保留 SSH/加密库）**：从 p140 删除 `rdpa_core_probe.ko`（4,466,984）+ wifi 用户态（1,152,346）+ `bcm_enet_probe.ko`（147,496）+ `pppd`（316,819）+ `dnsmasq`（384,043）+ `netifd`（261,779）+ `libnftables`（820,251）+ `libnftnl`（206,458）+ `libgmp`（434,257）等可凑 ~6.3–8.2 MB，但会改变网络/路由/自动加载语义，E1 的 enet/rdpa 对照也失去意义；不如方案 A/B 干净。非推荐。

无论哪个方案，**新镜像必须验证**：`load_payload`/`parse_cpio` 确认 entries、dhd/gbpmdiag/xrdp 均存在、总 raw ≤31,570,436；比较 sha 与版本；不覆盖 p140/p141。

### 4.4 E1 具体组与执行步骤（新 ELF 就绪后；4–6 次冷启）

**统一约束**：每次冷启只测一个组合；**禁止 rmmod dhd/xrdp/wl**；`xrdp stage3` 不可重入；失败只采证后 HA 断电再冷启（`M8-PLAN.md:173-174`）。E1 不需要手机 AP，只走串口。

**测量点**：
- `gbpmdiag` 只在 init/exit 打印 `total/avail/maxdyn`，并有 128-buffer 临时 alloc/free 自检（`gbpmdiag` 字符串/`gbpm_alloc_mult_buf`）。在需要读数的每一点：`insmod /lib/modules/6.18.69/gbpmdiag.ko; dmesg | grep -E 'gbpmdiag|bcm_gbpm'`；需要下一点时 `rmmod gbpmdiag`（诊断模块，不在禁卸名单；确认 `/sys/module/gbpmdiag` 存在后再卸）；若 `alloc128 rc` 非 0，说明当时 avail<128，本身就是耗尽证据。
- 关键日志：`gbpmdiag` 的 `total=%u avail=%u maxdyn=%u`、`alloc128 rc=`、`after alloc/free avail`；xrdp `feed ring id=%u chosen_entries=%u`、`feed entries %u alloc failed, try %u`；dhd `dhd_databuf_alloc`、`FATAL`、`RX ready`、`PCIE-MSI`、`wl0/wl1/wl2` 注册；`/proc/interrupts` 的 MSI 96/97/98 与 xrdp virq 36/39/40/52/53/54。

**组 (a)：只 dhd**（用方案 A/B 的 lean 镜像，modules.d 仅 bcm_support+bdmf；不加载 xrdp/enet/rdpa）
```sh
dmesg -c >/dev/null
insmod /lib/modules/6.18.69/gbpmdiag.ko; dmesg | grep -E 'gbpmdiag|bcm_gbpm'   # P0 基线
rmmod gbpmdiag
insmod /lib/modules/6.18.69/dhd.ko iface_name=wl dhd_mac_base=20:78:52:c9:7d:37
sleep 10
lsmod | grep -E '^dhd|^bcm_gbpm'
ip -o link | grep -E 'wl0|wl1|wl2'
dmesg | grep -E 'dhd_databuf|FATAL|PCIE-MSI|Register interface|wl[0-2]|Oops|panic|timeout'
insmod /lib/modules/6.18.69/gbpmdiag.ko; dmesg | grep -E 'gbpmdiag|bcm_gbpm'   # P2 dhd 后水位
```
判据：dhd 加载成功、无 `dhd_databuf_alloc` 失败、wl0/1/2 三接口出现；记录 P0/P2 的 avail 差（dhd 单独占用）。

**组 (b)：xrdp → dhd**（同一镜像；xrdp 先）  
`feed_entries` 分别取 16384、8192、4096 各一次冷启（至少 16384+8192；若时间允许加上 4096）。xrdp 参数用 stage3 且减少无关 TX/LPORT 副作用（已验证 stage3 要求 `enable_writes=1` L8949-8953；`lport_ports=0` 会跳过 lport L3943，但 `run_m3_rx` 仍会建 feed 环 L3603-3616；若日志未见 feed ring，再用 `lport_ports=0x1` 并记录）：
```sh
# 冷启后（每档只冷启一次）
insmod /lib/modules/6.18.69/gbpmdiag.ko; dmesg | grep -E 'gbpmdiag|bcm_gbpm'; rmmod gbpmdiag  # P0
insmod /lib/modules/6.18.69/bcm_lport_phys.ko  # 若未自动加载
insmod /lib/modules/6.18.69/xrdp_m3_probe.ko stage=3 enable_writes=1 feed_entries=16384 lport_ports=0 def_flow=0 tx_test=0 recycle_rings=0 diag=1
sleep 3
dmesg | grep -E 'xrdp_m3: (feed ring id|feed entries)|xrdp_m3: starting CPU RX|stage3 complete|Oops|panic'
insmod /lib/modules/6.18.69/gbpmdiag.ko; dmesg | grep -E 'gbpmdiag|bcm_gbpm'   # P1 xrdp 后
insmod /lib/modules/6.18.69/dhd.ko iface_name=wl dhd_mac_base=20:78:52:c9:7d:37
sleep 10
dmesg | grep -E 'dhd_databuf|FATAL|PCIE-MSI|Register interface|wl[0-2]|Oops|panic|timeout'
insmod /lib/modules/6.18.69/gbpmdiag.ko; dmesg | grep -E 'gbpmdiag|bcm_gbpm'   # P2 dhd 后
```
（若 `gbpmdiag` 已载不能重复加载：先 `rmmod gbpmdiag` 再 insmod；若 `rmmod` 失败，记录并保留该点读数；不要为了读数卸其他模块。）  
判据：xrdp `chosen_entries` 应等于请求档（若不足回退，记录实际档与 `alloc failed`）；dhd 无 alloc 失败、wl0/1/2 注册；P2 avail 记录。按模型预测（[中]，待测）：16384+16384 几乎吃尽 → dhd 后续 RX 分配很可能失败；8192/4096 才留出 ≥4096。

**组 (c)：dhd → xrdp**（每档冷启一次：16384、8192、4096）
```sh
insmod /lib/modules/6.18.69/gbpmdiag.ko; dmesg | grep gbpmdiag; rmmod gbpmdiag   # P0
insmod /lib/modules/6.18.69/dhd.ko iface_name=wl dhd_mac_base=20:78:52:c9:7d:37
sleep 10; ip -o link | grep wl
insmod /lib/modules/6.18.69/gbpmdiag.ko; dmesg | grep gbpmdiag; rmmod gbpmdiag   # P1 dhd 后
insmod /lib/modules/6.18.69/xrdp_m3_probe.ko stage=3 enable_writes=1 feed_entries=16384 lport_ports=0 def_flow=0 tx_test=0 recycle_rings=0 diag=1
sleep 3
dmesg | grep -E 'feed ring id|feed entries|FATAL|Oops|panic|bcm_gbpm'
insmod /lib/modules/6.18.69/gbpmdiag.ko; dmesg | grep gbpmdiag   # P2 最终
```
判据：xrdp `chosen_entries` 若请求 16384 变 8192/4096 说明 fallback；记录 `feed entries ... alloc failed`；最终 avail≥4096 为安全；dhd 后续动态 RX 是否仍正常（观察 dmesg/短时 ping 或 wl 状态；E1 不要求手机流量）。

**E1 理论占用表（含 16384 修正；[中] 估计，E1 实测校准）**

| 组/档 | 已占（理论） | 估计剩余 | 预期 |
|---|---:|---:|---|
| 空载 P0 | 0 | 32768 | gbpmdiag baseline |
| (a) dhd only | ~16384 | ~16384 | 应可加载；E1 测精确 delta |
| (b) xrdp 16384 → dhd | 16384 + ~16384 = ~32768 | ~0 | dhd 静态/动态分配大概率失败；**不安全** |
| (b) xrdp 8192 → dhd | 8192 + ~16384 = ~24576 | ~8192 | 可能可行（≥4096） |
| (b) xrdp 4096 → dhd | 4096 + ~16384 = ~20480 | ~12288 | 较安全 |
| (c) dhd → xrdp 16384 | ~16384 + 16384 = ~32768 | ~0 | chosen 可能 16384，但无余量，不满足安全水位 |
| (c) dhd → xrdp 8192 | ~16384 + 8192 = ~24576 | ~8192 | 可能安全（≥4096） |
| (c) dhd → xrdp 4096 | ~16384 + 4096 = ~20480 | ~12288 | 较安全 |

注：dhd 的实际占用可能随 `rx_budget`/自动加载 enet/rdpa、dongle 默认 RX post 而变化；上表仅以 ~16384 估计，**结论以 E1 日志 `gbpmdiag` 为准**。若 E1 显示 dhd 单载 >~24576，则任何 >2048 的 feed 都危险；若 dhd 远小于 16384，则 16384 也可能可共存，但不能先验假设。

**E1 风险/阻塞**：
- [高] E1 前置（含 dhd+xrdp 的 ELF）目前**不存在**；需先获得用户/构建批准做方案 A/B 新镜像（M8-PLAN `B2` 的 p148+ 计划要改）。
- [中] `xrdp_m3_probe` stage3 自身会做 `xrdp_power_reset`/硬件写（`xrdp_m3_probe_main.c:8949-9050`、`run_stage3`），可能影响 dhd 的 PCIe/MSI/lport；组 (a)/(b)/(c) 需区分“GBPM 不够”与“PCIe/电源复位导致 dhd 失败”。若 dmesg 是 PCIe 而非 `bcm_gbpm`/`dhd_databuf`，不能归因于 GBPM。
- [高] p140 无 dhd 且 p65 无 xrdp；不要尝试在板上热插模块或 `rmmod` 来拼；仅冷启新 ELF 一次一测。
- [高] `feed_entries=16384` 真实耗 16384，E1 结果出来前不要把生产默认值定为 16384；候选安全默认优先测 8192/4096。

---

## 5. Windows 侧 adb 只读检查

执行（只读，不启动测试）：

```sh
ADB="/mnt/c/Program Files/i4AirPlayer/adb/adb.exe"
"$ADB" version
"$ADB" devices
```

结果：
- adb 1.0.41 / 36.0.0-13206524（安装在 `C:\Program Files\i4AirPlayer\adb\adb.exe`）；
- `54548837	device`（手机已授权、在线）。

结论：**adb 与手机可见性就绪**（[高]）。未运行 `svc wifi`、未连接 AP、未测速、未改任何手机设置/网络配置、未启停 Windows 服务；未做无线/热状态检查（超出只读检查范围）。

---

## 6. 未决问题 / 需板测或决策

1. **[高优先级/阻塞 E1] E1 专用 ELF 选择**：p140 无 dhd；p65 无 xrdp；容量仅 68–69 KiB / 156 B。需批准方案 A（p140 lean+dhd+gbpmdiag）或方案 B（p65 lean+xrdp）并构建、校验容量/条目；本次未构建。
2. **HE/11ax 能力未测**：`rtecdc.bin` 位于 `.../43684b0/`（p65/p140 均含），硬件品类可能支持 Wi-Fi 6，但 6.18 dhd 是否向 nl80211 上报 HE 在本离线阶段无证据；W2 必须先用 `hostapd -dd`/dmesg/驱动能力确认，再决定是否启用 `ieee80211ax=1` + `he_*`。不确认就不能声称 6G/HE 支持。
3. **VHT/HT token 的 dhd 接受度**：binary 含 token 不等于 dhd 接受；先按最小集测试，按 README 回退阶梯；HT40 2G/US 监管与 VHT40 降级待实测。
4. **W1 wl0 基线未测**：需手机+板按 §3.1 采集；p65 无 wl0 历史吞吐。W1 的 60s 整文件口径与 p65 10s/20s `--max-time` 口径不同，报告并排时须注明，避免把口径差误判为回归。
5. **host↔board L2/L3**：`M8-PLAN.md:179` 已知 Windows 宿主到板未通；W1/W2 用板端 HTTP 服务器可绕开宿主数据面；E4 若需宿主打流，必须先修宿主路由/防火墙/portproxy 并留档。
6. **E1 理论占用待实测**：p55 `avail=16384` 是混合基线（含当时加载项）且旧文按 16383 计；dhd 单载精确占用、enet/rdpa 自动加载影响、GBPM fallback 行为须由 E1 冷启实测。
7. **`start-wifi.sh -C` 与 VHT80 center 不联动**：已在 §1.4 说明；W2 用 alt-ch149 绕过，W3/W4 需脚本改进或按频道模板，否则长期配置容易重现非法 VHT80。
8. **集成与 MD5 未执行**：本次有意不改 `immortalwrt/files` / `root` / `MD5SUMS`；W3/W4 集成后需重跑 `verify.sh` 确认 PASS=243，并重算 4 个模板 MD5（§2.3）。
9. **`verify.sh` 不校验值语义**：它只查 key 在 binary 中；例如 `vht_oper_centr_freq_seg0_idx=999`、`wmm_enabled=2` 可能仍 PASS。因此 verify PASS 不能替代 hostapd `-dd`/板测。

---

## 7. 证据索引（可复核）

**输入/计划**
- `docs/plans/M8-PLAN.md:20,113-115,120-123,133-137,173-174,179`
- `docs/plans/M8-wan-wifi.md:25-26,47-52,60,66-68,104-105,133-137`

**模板/脚本**
- `immortalwrt/files/etc/wifi/hostapd-2g.conf:1-13`
- `immortalwrt/files/etc/wifi/hostapd-wpa2.conf:1-16`
- `immortalwrt/files/etc/wifi/hostapd-5g.conf:1-12`
- `immortalwrt/files/etc/wifi/hostapd-5g-wpa2.conf:1-16`
- `immortalwrt/files/usr/sbin/start-wifi.sh:18,223,256-262,285-301,308-322,331`
- `immortalwrt/files/lib/modules/6.18.69/{dhd.ko,gbpmdiag.ko}`（存在，尺寸见 §4.1）
- `port/owrt-test/wifi-userland/verify.sh:6-24,198-248,303-340`
- `port/owrt-test/wifi-userland/MD5SUMS`（21 项，含 4 模板）
- 草案：`port/wifi/m8-drafts/{README.md,hostapd-*.conf,alt-ch149/*.conf}`

**p65 基线/运行日志**
- `port/owrt-test/logs/p65-perf-summary.txt`
- `port/owrt-test/logs/p65-perf-wl1.txt:1-38`（单流 10s 176.10；4 并发 20s 203.23；上传 10s 220.37；60s ping 0 loss；MSI）
- `port/owrt-test/logs/p65-perf-wl2.txt:1-34`（108.82/108.47、上传 183.35、MSI）
- `port/owrt-test/logs/p65perf-dhd-load.txt:1-40`（`insmod dhd.ko iface_name=wl dhd_mac_base=20:78:52:c9:7d:37`）
- `port/owrt-test/p65perf-srv.c:12-66`（GET 512MiB、sink 模式、fork）
- `port/owrt-test/p65perf-bench.sh:1-10`（基线 `--max-time` 口径，W1 主口径不沿用）
- `port/owrt-test/p65perf-fetch-srv.txt`、`p65perf-start-srv.txt`、`p65perf-ap-start.txt`

**GBPM/xrdp/dhd 代码与镜像**
- `port/support/bcm_gbpm.c:24-26,220-225,234-272,284-289,314-334`
- `port/xrdp/xrdp_m3_probe_main.c:232,2866-2941,3091-3110,3569-3616,8949-9053,9019-9050`
- `port/xrdp/gen-src/rdp_subsystem/rdp_cpu_ring.c:413-448,1193-1214`
- `port/xrdp/gen-src/rdp_subsystem/rdp_cpu_ring_inline.h:589-636`
- `port/wifi/hnd17-src/glue/dhd_nbuff.c:1105-1127,1247`、`dhd_nbuff.h:432`、`dhd_msgbuf.c:122,3662-3668,3821-3823`
- `port/owrt-test/k618p140.elf`（sha `e7ff4c91…be16d2`）、`/mnt/c/tftproot/k618p140.elf`（同）
- `port/owrt-test/k618p65.elf` / `/mnt/c/tftproot/k618p65.elf`（sha `ab7bdef3…61ae`）
- `port/owrt-test/logs/p140-repack.txt:2-10`
- `port/owrt-test/logs/p65perf-boot-cmd.log`、`p65perf-ap-start.txt`、`p65perf-ap-all-state.txt`

**只读主机检查**
- Windows adb：`C:\Program Files\i4AirPlayer\adb\adb.exe`，`adb devices` → `54548837 device`
