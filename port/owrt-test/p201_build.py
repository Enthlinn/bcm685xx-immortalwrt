#!/usr/bin/env python3
"""p201_build.py -- BGW320-505 M8 p201 / p201off (SFP-3 P3 US TX path + p200 RX).

p201    = base k618p190.elf (p190 LAN params/overlay, 0x13)
          + p201 xrdp_m3_probe.ko (p200 RX fixes sfp_fix_mask=0x3f + p201 US TX:
            flow0/tc0->US QM queue, US basic scheduler 0->BBH_TX[8], flow2port
            flow0->port0, TX descriptor lan=0/wan_flow_source_port=0)
          + p198 bcm_support_probe.ko (gearbox 0x8014402c=0x1f, AE10 SerDes,
            4.1.45 XifInit; sfp rescan)
          + p191 bcm_lport_phys.ko (unchanged)
          + p201_overlay 60-xrdp-m3 (p190 params + pon_mode=ae10 pon_laser=1
            + sfp_dp=1 sfp_dp_mask=0xf sfp_rx_path=0 sfp_tx_path=1
            + sfp_us_queue=-1 sfp_fix_mask=0x3f sfp_dp_diag=1)
p201off = same modules + p201off_overlay (pon_mode=off pon_laser=0 sfp_dp=0)
DTB     = k618p190.dtb (sha256 910816d4...29c5, identical to p199/p200)
          copied to k618p201.dtb / k618p201off.dtb.

Refuses to overwrite existing outputs and verifies earlier images are intact.
Does not touch M9, the board, serial, TFTP router or eMMC.
"""
import hashlib
import os
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import repack_m3 as R  # noqa: E402

TAG = "p201"
SUPPORT_KO = HERE.parent / "support" / "bcm_support_probe.p198.ko"
XRDP_KO = HERE.parent / "xrdp" / "xrdp_m3_probe.p201.ko"
LPORT_KO = HERE / "bcm_lport_phys.p191.ko"
KO_S_NAME = "lib/modules/6.18.69/bcm_support_probe.ko"
KO_X_NAME = "lib/modules/6.18.69/xrdp_m3_probe.ko"
KO_L_NAME = "lib/modules/6.18.69/bcm_lport_phys.ko"
MODS_NAME = "etc/modules.d/60-xrdp-m3"

BASE_ELF = HERE / "k618p190.elf"
BASE_ELF_SHA = "9ebb17358d7ab3338b52a0eae065561bd59a1696c499628b3519cedbd960a66f"
BASE_DTB = HERE / "k618p190.dtb"
BASE_DTB_SHA = "910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5"
LPORT_SHA = "ab17a5c4b8701a276072c271fda3a61b740975ba6512d23928f67cb21c55ba4a"
SUPPORT_SHA = "ff01d1094b7bf98931fefb77ebbd2381f7a9adf04eb602ecf42320f2dbba50db"
XRDP_SHA = "4c83b7794647d05d0d9719ca753cdd2939eaea367566f3f6d926dff0307474dc"

OUTS = {
    "p201": (HERE / "p201_overlay", HERE / "k618p201.elf", HERE / "k618p201.dtb"),
    "p201off": (HERE / "p201off_overlay", HERE / "k618p201off.elf", HERE / "k618p201off.dtb"),
}

EXPECT = {
    "k618p187.elf": "4e59a08c71482c7ade885a33adc56d289a02e04a0508aaf8424647c4925ee64a",
    "k618p188.elf": "27951f4519244cc13eda06015bb6ac79609bc071ab115b1f2cc01abdba6ed63e",
    "k618p189.elf": "31c11b29ec55b04422427fabfc86feeca6a3015764dbe622b1987a473e1923b5",
    "k618p190.elf": BASE_ELF_SHA,
    "k618p190w.elf": "ead2e6ee606505233ced50ba4913744f5e38bfc5b4e864513ffb8035cf86e07c",
    "k618p190.dtb": BASE_DTB_SHA,
    "k618p191.elf": "057d3c523e7325ccd8a2252f93e919f0d20923d0b71629c1ba9a93a4fcb09525",
    "k618p191.dtb": BASE_DTB_SHA,
    "k618p192.elf": "70f7f1df717789a0eb79721e59f288492fd2075d678619f89af08d071212a360",
    "k618p192.dtb": BASE_DTB_SHA,
    "k618p192m.elf": "dcb7f26f1af55dda6c51060e05e648e389a8d7081d010243d8cf661a7180a75e",
    "k618p193.elf": "b79e02bc361f9ce049d0a0eb2dd58743fc8139c1dede19ed802a0f8a7feeff4a",
    "k618p193.dtb": BASE_DTB_SHA,
    "k618p194.elf": "183ffbf2d47556dea15e0b850d5180c98c638770a1b6258216428b568a8d124b",
    "k618p194m.elf": "4c01cfbb1aa1b2445b9667917d959ffb2257eb5a6dc83b7fad37719f64f6d223",
    "k618p195.elf": "83d4d6578125d2e8ee2dfea16b19767f68c4a514cb1b5335fea91839feda0c21",
    "k618p195off.elf": "935a2874086e08fa615894b17b73107e6718e64115c63c8438d9f70f58703fb1",
    "bcm_lport_phys.p191.ko": LPORT_SHA,
    "../xrdp/xrdp_m3_probe.p192.ko": "d02b4467a74a215bd118150b683c31503bac8b0fc4098abccedf89e7ac4f2767",
    "../xrdp/xrdp_m3_probe.p194.ko": "d3b41648dde8fbbf68c9dc40a5ddb027bf4483517464be14d845fee327cffc05",
    "../support/bcm_support_probe.p193.ko": "a65e27df2e1f73608c71437e6aabba372a059c5bc575b6c1301958e1ce409c81",
    "../support/bcm_support_probe.p195.ko": "f988dcf8d1da292c0f2ddef7adbadb187d94a4171b6d762a15216e5feb1e5a40",
    "../xrdp/xrdp_m3_probe.p195.ko": "d64e5bf26580b0e716735a060b55f0366040457678cc73fc997b25e46d026ae7",
    "k618p196.elf": "39220c5829b9c7dd1fe166b12ecd072259e0a9060d57ef54ef6ded342326c5e6",
    "k618p198.elf": "9eb78b16f404d64d7358943089c451e995b8cecbf28219ec2f75e22844d9a0e8",
    "k618p198off.elf": "71bf86c6e8bcc042e992789f328043ee519d7ef8ff35ac8a7ecffcc829bf2404",
    "../support/bcm_support_probe.p198.ko": SUPPORT_SHA,
    "../xrdp/xrdp_m3_probe.p198.ko": "ae381c8c1b47ef29ace09405a12964cb2d92a37db931e4d69308cbe6540cb816",
    "../xrdp/xrdp_m3_probe.p199.ko": "2d06c610c7cc82c7b56d59902938cecd230d58206a7cb02bb9fe993282ca2d92",
    "k618p199.elf": "f29e31f6d1f412c115238a0f1692a8431454e5bf1dbfae6544e214c8a9111fdd",
    "k618p199.dtb": BASE_DTB_SHA,
    "k618p199off.elf": "b5e56bbef1a92a3abe496dffc8f19c419f6bc44880fc008acb1c25b16f660934",
    "k618p199off.dtb": BASE_DTB_SHA,
    "../xrdp/xrdp_m3_probe.p200.ko": "c57240102bd4c6090ba94d43d5f8a2d4ab43f1ee4d2326164b0a59a8076c5fab",
    "k618p200.elf": "9b0ba89ed22b80830a356a19d222c9c7af07c597b1bf41b8bc839283ddd96cf9",
    "k618p200.dtb": BASE_DTB_SHA,
    "k618p200off.elf": "849aa28c5eb21c8aa22e1ff44f0b56da2fe3270f248ac2f84ea2f6bfab420731",
    "k618p200off.dtb": BASE_DTB_SHA,
    "k618p200x.elf": "917415ae20b4568c046c029d03592c2b6797dad0bd41eaa39a6e0bcbab7358e2",
    "k618p200x.dtb": BASE_DTB_SHA,
}
KEY_KEEP = [
    "etc/board.d/02_network",
    "etc/uci-defaults/99-xrdp-m3-br-mac",
    "etc/config/firewall",
    "etc/config/dhcp",
    "etc/rc.local",
    "etc/modules.d/50-dhd",
    "lib/modules/6.18.69/dhd.ko",
    "usr/sbin/wifi-autostart.sh",
    "lib/functions/uci-defaults.sh",
    "bin/config_generate",
]


def sha(b):
    return hashlib.sha256(b).hexdigest()


def atomic_write(path, data, mode=0o644):
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp = tempfile.mkstemp(prefix=path.name + ".", suffix=".tmp", dir=str(path.parent))
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.chmod(tmp, mode)
        os.replace(tmp, path)
    except Exception:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise


def build_one(tag, overlay_dir, out_elf, out_dtb):
    mods_file = overlay_dir / MODS_NAME
    if not mods_file.is_file():
        raise R.RepackError(f"{tag}: {mods_file} missing")
    mods_data = mods_file.read_bytes()
    if b"pon_mode=" not in mods_data or b"pon_laser=" not in mods_data:
        raise R.RepackError(f"{tag}: overlay 60-xrdp-m3 missing pon_mode/pon_laser")
    if tag == "p201" and (b"pon_mode=ae10 pon_laser=1" not in mods_data or
                          b"sfp_dp=1" not in mods_data or b"sfp_fix_mask=0x3f" not in mods_data or
                          b"sfp_rx_path=0" not in mods_data or b"sfp_tx_path=1" not in mods_data):
        raise R.RepackError("p201: overlay missing ae10/laser=1/sfp_dp=1/sfp_fix_mask=0x3f/sfp_rx_path=0/sfp_tx_path=1")
    if tag == "p201off" and (b"pon_mode=off pon_laser=0" not in mods_data or b"sfp_dp=0" not in mods_data):
        raise R.RepackError(f"{tag}: overlay missing off/laser=0/sfp_dp=0")
    if out_elf.exists() or out_dtb.exists():
        raise R.RepackError(f"{tag}: output exists, refusing to overwrite: {out_elf}")

    ko_s = SUPPORT_KO.read_bytes()
    ko_x = XRDP_KO.read_bytes()
    ko_l = LPORT_KO.read_bytes()
    print(f"==== {tag}: overlay {overlay_dir.name}/{MODS_NAME} {len(mods_data)} B sha256={sha(mods_data)}")
    for ln in mods_data.decode().splitlines():
        if "xrdp_m3_probe" in ln:
            print(f"       {ln.strip()}")
    print(f"     input support {SUPPORT_KO.name} {len(ko_s)} B sha256={sha(ko_s)}")
    print(f"     input xrdp    {XRDP_KO.name} {len(ko_x)} B sha256={sha(ko_x)}")
    print(f"     input lport   {LPORT_KO.name} {len(ko_l)} B sha256={sha(ko_l)}")

    base_prefix, base_payload = R.load_payload(BASE_ELF)
    entries, raw_end, raw_size, stored = R.inspect_archive(base_payload, str(BASE_ELF))
    real = [e for e in entries if e.name != R.TRAILER]
    by = {e.name: e for e in real}
    base_mods = base_payload[by[MODS_NAME].data_start:by[MODS_NAME].data_end]
    if base_mods != (HERE / "p190_overlay" / MODS_NAME).read_bytes():
        raise R.RepackError(f"{tag}: base 60-xrdp-m3 differs from p190_overlay")
    max_ino = max(e.fields[0] for e in real)
    now = int(HERE.stat().st_mtime)

    new_data = {KO_S_NAME: ko_s, KO_X_NAME: ko_x, KO_L_NAME: ko_l, MODS_NAME: mods_data}
    replaced = {}
    nxt = max_ino + 1
    for name, data in new_data.items():
        e = by[name]
        fields = list(e.fields)
        fields[0] = nxt
        nxt += 1
        fields[5] = now
        raw = R.build_entry(name, data, template_fields=fields)
        replaced[name] = (raw, fields[0], data)

    parts = []
    for e in entries:
        if e.name == R.TRAILER:
            continue
        parts.append(replaced[e.name][0] if e.name in replaced else e.raw)
    parts.append(entries[-1].raw)
    new_archive = b"".join(parts)
    new_size = R.align512(len(new_archive))
    if new_size > R.CAPACITY:
        raise R.RepackError(f"{tag}: archive too large")
    gap = R.SIZE_OFF - (R.CPIO_START + new_size)
    if gap < 0:
        raise R.RepackError(f"{tag}: negative gap")
    payload = (base_payload[:R.CPIO_START] + new_archive +
               b"\x00" * (new_size - len(new_archive)) + b"\x00" * gap +
               new_size.to_bytes(R.SIZE_FIELD_LEN, "little") +
               base_payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:])
    if len(payload) != len(base_payload):
        raise R.RepackError(f"{tag}: payload length changed")
    out = base_prefix + payload

    ge, g_raw_end, g_raw_size, g_stored = R.inspect_archive(payload, tag)
    greal = [e for e in ge if e.name != R.TRAILER]
    gby = {e.name: e for e in greal}
    if len(ge) != len(entries) or len(greal) != len(real):
        raise R.RepackError(f"{tag}: entry count changed")
    if g_stored != new_size or g_raw_size != len(new_archive):
        raise R.RepackError(f"{tag}: size field mismatch")
    for e in real:
        if e.name in replaced:
            continue
        if gby[e.name].raw != e.raw or gby[e.name].fields != e.fields:
            raise R.RepackError(f"{tag}: retained entry changed {e.name!r}")
        if e.name in KEY_KEEP and gby[e.name].raw != by[e.name].raw:
            raise R.RepackError(f"{tag}: key overlay entry changed {e.name!r}")
    for name, (raw, ino, data) in replaced.items():
        g = gby[name]
        if g.raw != raw or g.size != len(data):
            raise R.RepackError(f"{tag}: replaced raw/size mismatch {name!r}")
        if sha(payload[g.data_start:g.data_end]) != sha(data):
            raise R.RepackError(f"{tag}: replaced content mismatch {name!r}")
    if payload[:R.CPIO_START] != base_payload[:R.CPIO_START] or \
       payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:] != base_payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:]:
        raise R.RepackError(f"{tag}: pre/post payload changed")
    if payload[R.CPIO_START + new_size:R.SIZE_OFF] != b"\x00" * gap:
        raise R.RepackError(f"{tag}: gap non-zero")

    dtb = BASE_DTB.read_bytes()
    atomic_write(out_elf, out)
    atomic_write(out_dtb, dtb)
    if sha(out_elf.read_bytes()) != sha(out) or sha(out_dtb.read_bytes()) != sha(dtb):
        raise R.RepackError(f"{tag}: post-write sha mismatch")

    rp, rpl = R.load_payload(out_elf)
    re_, _, _, _ = R.inspect_archive(rpl, str(out_elf))
    re_real = [e for e in re_ if e.name != R.TRAILER]
    rby = {e.name: e for e in re_real}
    if rp != base_prefix or len(re_) != len(entries):
        raise R.RepackError(f"{tag}: readback prefix/count mismatch")
    for e in real:
        if e.name not in replaced and rby[e.name].raw != e.raw:
            raise R.RepackError(f"{tag}: readback retained entry changed {e.name!r}")
    if rpl[rby[KO_S_NAME].data_start:rby[KO_S_NAME].data_end] != ko_s or \
       rpl[rby[KO_X_NAME].data_start:rby[KO_X_NAME].data_end] != ko_x or \
       rpl[rby[KO_L_NAME].data_start:rby[KO_L_NAME].data_end] != ko_l:
        raise R.RepackError(f"{tag}: embedded module readback mismatch")
    if rpl[rby[MODS_NAME].data_start:rby[MODS_NAME].data_end] != mods_data:
        raise R.RepackError(f"{tag}: embedded 60-xrdp-m3 readback mismatch")
    if rpl[rby["etc/board.d/02_network"].data_start:rby["etc/board.d/02_network"].data_end] != \
       (HERE / "p190_overlay" / "etc/board.d/02_network").read_bytes():
        raise R.RepackError(f"{tag}: 02_network differs from p190_overlay")

    print(f"     OUT {out_elf.name}: {len(out)} B md5={hashlib.md5(out).hexdigest()} sha256={sha(out)}")
    print(f"     OUT {out_dtb.name}: {len(dtb)} B md5={hashlib.md5(dtb).hexdigest()} sha256={sha(dtb)}")
    print(f"     entries={len(ge)} real={len(greal)} raw={g_raw_size} padded={g_stored} slack={R.CAPACITY - g_stored}")
    print(f"     replaced {KO_S_NAME}: {by[KO_S_NAME].size} -> {gby[KO_S_NAME].size} sha256={sha(ko_s)}")
    print(f"     replaced {KO_X_NAME}: {by[KO_X_NAME].size} -> {gby[KO_X_NAME].size} sha256={sha(ko_x)}")
    print(f"     replaced {KO_L_NAME}: {by[KO_L_NAME].size} -> {gby[KO_L_NAME].size} sha256={sha(ko_l)}")
    print(f"     replaced {MODS_NAME}: {by[MODS_NAME].size} -> {gby[MODS_NAME].size} sha256={sha(mods_data)}")
    for name in KEY_KEEP:
        g = rby[name]
        print(f"     = {name} size={g.size} sha256={sha(rpl[g.data_start:g.data_end])} (raw-identical to base: True)")


def main():
    for name, want in EXPECT.items():
        p = (HERE / name).resolve()
        if not p.is_file() or sha(p.read_bytes()) != want:
            raise R.RepackError(f"earlier image changed/missing: {name}")
    if sha(BASE_DTB.read_bytes()) != BASE_DTB_SHA:
        raise R.RepackError("p190 dtb sha changed")
    for tag, (ov, out_elf, out_dtb) in OUTS.items():
        build_one(tag, ov, out_elf, out_dtb)
    for name, want in EXPECT.items():
        if sha((HERE / name).resolve().read_bytes()) != want:
            raise R.RepackError(f"earlier image changed after build: {name}")
    print("\np201_build.py OK: k618p201.elf/.dtb + k618p201off.elf/.dtb (base/p190-p200 untouched)")


if __name__ == "__main__":
    try:
        sys.exit(main())
    except R.RepackError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)
