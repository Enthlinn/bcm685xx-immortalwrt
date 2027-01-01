# M8 hw-m2 E5 p219 构建与运行时 TCAM 诊断说明

## 1. 目标

基于 p218f（`k618p218f.elf`），仅做**诊断增强**，定位 p218f 中 TCAM 规则未命中
的原因（force_ic 选择 module4/5、`shadow_cmd_table` 轮换、cmd table 运行时内容
与 host key 布局不一致）。所有参数与 p218f 完全一致（`e5_force_ic=1` 等），
无新参数、无行为变化。

## 2. 代码改动（`port/xrdp/xrdp_m3_probe_main.c`）

- 版本：`XRD_M3_VERSION` = `m3-2027-01-01-p219`（line 108）。
- `xrdp_m3_rnr_dmem_format()`（~4186）：
  - fixed 窗口 `{0x1e00, 0x22}` → `{0x1e00, 0x1c0}`（line 4196），覆盖 7 个
    64B 槽 `0x1e00/0x1e40/0x1e80/0x1ec0/0x1f00/0x1f40/0x1f80`；
  - 首行 ranges 摘要同步为 `1e00:1c0`（line 4210）。
- `xrdp_m3_dbg_rnr_dmem_read()`（~4650）：kzalloc 8192→16384，format 参数
  8192→16384（line 4667/4670）。3 核 × 约 3.2KB 文本可容纳。
- `xrdp_m3_p217_tcam_flow_format()`（~1379）：env 行后新增一行（~1422-1458）：
  对 core 4/5/6 通过 `ioremap(0x82300000/0x82320000/0x82340000 + 0x1ae0, 0x20)`
  读取 `cfg[4]`（IP_FLOW_DS）与 `cfg[5]`（IP_FLOW_US）的 BE u16：
  - `0x1ae4`/`0x1af4` cmd_table → `cfg4_cmd` / `cfg5_cmd`
  - `0x1ae6`/`0x1af6` scratch → `cfg4_scratch` / `cfg5_scratch`
  - `0x1ae8`/`0x1af8` key_size → `cfg4_ks` / `cfg5_ks`
  打印格式：
  `xrdp_m3: p219 tcam_flow cfg4/5 (BE u16 @0x1ae0+4/6/8 and 0x1af0+4/6/8): c4[cfg4_cmd=0x1e80 cfg4_scratch=0x00c0 cfg4_ks=32 cfg5_cmd=0x1f00 cfg5_scratch=0x00c0 cfg5_ks=32] ...`
  其中数值经 `(raw>>8)|(raw<<8)` 转成 DMEM 大端显示。

## 3. 参数（与 p218f 完全一致）

overlay `p218f_overlay/etc/modules.d/60-xrdp-m3`（sha256 `aa6d0a7a…9974`）原样
复用：`e5_force_ic=1 e5_tcam_table=5 e5_tcam_in_vport=1 e5_tcam_src=192.168.1.171
e5_tcam_dst=10.0.0.2 e5_tcam_sport=12352 e5_tcam_dport=54332 e5_tcam_proto=17
e5_tcam_action=0 e5_tcam_trap=flow e5_tcam_auto=0 e5_enable=1 ffc=1 ...`，无新增参数。

## 4. 板测用法（建议顺序）

1. 启动 p219，`cat /sys/kernel/debug/xrdp_m3/tcam_flow` 看新增 cfg 行：
   确认 core4/5/6 各自 `cfg4_cmd/cfg5_cmd` 当前值（是否仍是 0x1e80/0x1f00 或
   因 `shadow_cmd_table` 轮换变为 0x1f40/0x1e80 等），并与 `cat rnr_dmem`
   的 `0x1e00..0x1fbf` 全槽 dump 对照。
2. 加 `table=5` 且 `in_vport=1` 的规则（p218f 默认 key；注意此前实际匹配包
   in_vport=1，而不是 2）：
   `echo "add table=5 in=1" > tcam_flow`
   然后 `cat tcam_flow`、`cat tcam_cnt`、`cat rnr_dmem`（查 0x1e80 与 0x1f00
   的前几条 4B 命令：b0=src_offset、b1=cmd/size、b3=dst_offset；终止项
   `src=table_id=5, size=1, term=1, dst=31` → 字节 `05 10 00 9f`），再发包。
3. 判据：
   - 命中的话：`tcam_cnt`/counter 增长、`m9`/`r2` 保持 0（action=forward）、
     目标口 pktmon 收到重写帧；`e5_dump_pb` 的 `scr_key[192..223]` 尾字节
     `01 11 05`，`key[0..3]` 与 `cfg5_cmd` 指向的命令表布局一致；
   - 不命中：对照 `cat rnr_dmem` 的 `0x1f00` 槽命令是否与 host key 布局一致，
     分辨 H-a（运行时 cmd table 不是刚加的规则）vs H-b/H-c；
   - 可另测 `add table=4 in=1`（rule-based DS）观察在 `r12[26]` 方向位下
     是否被使用（§21.3 H-d）。
4. `tcam_flow` 的 cfg 行也会出现在 `tcam_flow` read 中（同时 `tcam_cnt` 的
   core4 SYS_CONF byte5 仍可确认 `force_ic=1`）。

## 5. 构建与产物

- 模块：BUILD_RC=0，main.c warning=0/error=0，`nm -u` 154；未 strip ko
  7250248 B sha256 `669168b3…10c8`；strip 后 `xrdp_m3_probe.p219.ko`
  1839984 B sha256 `9056c95e…08a3`（md5 `d55226b6…5f6b`）。
- 基线与 overlay：`k618p218f.elf` sha256 `b1b6e105…96a6`（未修改）；
  `p218f_overlay` sha256 `aa6d0a7a…9974` 原样复用；DTB `910816d4…29c5`。
- `p219_build.py` sha256 `606dc208…9a9e`，log `logs/p219-build.log` sha256
  `d766a633…a1d`。
- `k618p219.elf` 43425800 B，md5 `817654bd93293705f0ef22e1ef720e7d`，
  sha256 `dc54c8a6a02d7848e3d8cf0066ddd9ecc0bd22eb28ee3a6c303bcae0d6fcf40c`；
  `k618p219.dtb` 7661 B，md5 `3e9ecab17c3cfdecfec12f151f0342bc`，
  sha256 `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5`。
- raw/padded/slack = `28946756 / 28946944 / 2623492`；嵌入 ko 回读 sha256
  `9056c95e…08a3` 一致。
- 已拷 `/mnt/c/tftproot` 与 `root@192.168.6.2:/tmp/tftp`，sha 核对一致。

## 6. 风险与未验证项

- 纯诊断改动；`rnr_dmem` 输出变长（约 10KB），若串口单行截断，可通过
  `cat rnr_dmem | grep`/分段筛选；16384 buffer 仅覆盖固定的 3 核 10 段，
  不会动态溢出（每段按 size 剩余截断）。
- cfg 读取为 ioremap 后 readw + BE 交换；2 字节字段位置依据 §21 的字节
  dump（`017c 01f0 1e80 00c0 0020`）推断，若实际布局不同则以 `rnr_dmem`
  hex dump 为准。
- p219 未上板；不改变 p218f 已观察行为，因此若 p218f 中 `table=5, in=1`
  规则本来就正确则 p219 只是提供运行时可观测性。
