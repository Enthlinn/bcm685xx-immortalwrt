#!/usr/bin/env python3
"""
BGW320 M8 p225 build: (1) SFP single-knob A/B repack reusing p224 ko (no ko rebuild):
  p225h = p224l overlay + sfp_bridge_hash=1 sfp_arl_en=0
  p225a = p224l overlay + sfp_bridge_hash=0 sfp_arl_en=1
(2) p225 FDB sync strict-mode storm fix: stripped p225 xrdp_m3_probe.ko in
  p225  = p224l overlay (PRODUCT DEFAULT bridge_lan_only=0)
  p225s = p224s overlay (strict bridge_lan_only=1 + sfp_bridge_hash=1 sfp_arl_en=1)
Base ELF = k618p223.elf (untouched); DTB sha 910816d4...29c5.
Both p225h/p225a embed the SAME p224 ko (sha 9ff6aae4...), p225/p225s embed the
new p225 ko. Overlay readback proof: p225 is byte-identical to p224l overlay;
p225h/p225a differ from p224l ONLY by the two SFP params. Refuses overwrite;
readback-verifies entries/ko. Rollback: p224l.elf/p224.elf/p223.elf.
"""
import hashlib, os, sys, tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import repack_m3 as R  # noqa: E402

KO_X_NAME = "lib/modules/6.18.69/xrdp_m3_probe.ko"
MODS_NAME = "etc/modules.d/60-xrdp-m3"
BASE_ELF = HERE / "k618p223.elf"
BASE_DTB = HERE / "k618p223.dtb"
BASE_ELF_SHA = "c8470105fc1c9bed3332a90c0bcd7e8fadd08081a2679b633f1f05d4a910ffa4"
BASE_DTB_SHA = "910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5"
P223_KO = HERE.parent / "xrdp" / "xrdp_m3_probe.p223.ko"
P223_KO_SHA = "2208bf39b8caa29e90d8ec21347dbd53513a856bb012a1beb43093db44c98e56"
P224_KO = HERE.parent / "xrdp" / "xrdp_m3_probe.p224.ko"
P224_KO_SHA = "9ff6aae48e6c1ae71e7d0b2a65bc39fe96c94981b3cda03d1328c7de20436b49"
P225_KO = HERE.parent / "xrdp" / "xrdp_m3_probe.p225.ko"
P225_KO_SHA = "89366d7b77ba9c05311201420cbab8c8135c6b3e95e997aadaa8c07036d582de"

JOBS = [
    ("p225", HERE / "p225_overlay", HERE / "k618p225.elf", HERE / "k618p225.dtb"),
    ("p225s", HERE / "p225s_overlay", HERE / "k618p225s.elf", HERE / "k618p225s.dtb"),
    ("p225h", HERE / "p225h_overlay", HERE / "k618p225h.elf", HERE / "k618p225h.dtb"),
    ("p225a", HERE / "p225a_overlay", HERE / "k618p225a.elf", HERE / "k618p225a.dtb"),
]
EXPECT = {
    "k618p223.elf": BASE_ELF_SHA,
    "k618p223.dtb": BASE_DTB_SHA,
    "k618p221.elf": "0159083d43204e872c5129b231801bb0c810fa2b970a7adcf17dced28f763267",
    "k618p190.elf": "9ebb17358d7ab3338b52a0eae065561bd59a1696c499628b3519cedbd960a66f",
    "../support/bcm_support_probe.p198.ko": "ff01d1094b7bf98931fefb77ebbd2381f7a9adf04eb602ecf42320f2dbba50db",
    "bcm_lport_phys.p191.ko": "ab17a5c4b8701a276072c271fda3a61b740975ba6512d23928f67cb21c55ba4a",
    "../xrdp/xrdp_m3_probe.p223.ko": P223_KO_SHA,
    "../xrdp/xrdp_m3_probe.p224.ko": P224_KO_SHA,
    "../xrdp/xrdp_m3_probe.p225.ko": P225_KO_SHA,
}
BASE_PARAMS = [
    b"lport_ports=0x13", b"nd_lport_mask=0x13", b"phy_init=1", b"netdev_mode=1",
    b"diag=0", b"pon_mode=ae10", b"sfp_dp=1", b"bridge_iso_map=",
    b"bridge_lan_only=", b"arl_bridge_sync=", b"arl_fdb_sync=",
    b"arl_learn=", b"arl_age_sec=", b"def_flow=1", b"def_flow_action=2",
    b"def_flow_mode=0", b"ffc=0", b"tx_qos_map=1", b"e5_enable=0",
]
WANT = {
    "p225": [
        b"arl_learn=1", b"arl_age_sec=300", b"bridge_iso_map=0x3f",
        b"bridge_lan_only=0", b"arl_bridge_sync=1", b"arl_fdb_sync=1",
        b"sfp_bridge_hash=0", b"sfp_arl_en=0", b"bc_mc_to_cpu=1",
    ],
    "p225s": [
        b"arl_learn=1", b"arl_age_sec=300", b"bridge_iso_map=0x3f",
        b"bridge_lan_only=1", b"arl_bridge_sync=1", b"arl_fdb_sync=1",
        b"sfp_bridge_hash=1", b"sfp_arl_en=1", b"bc_mc_to_cpu=1",
    ],
    "p225h": [
        b"arl_learn=1", b"arl_age_sec=300", b"bridge_iso_map=0x3f",
        b"bridge_lan_only=0", b"arl_bridge_sync=1", b"arl_fdb_sync=1",
        b"sfp_bridge_hash=1", b"sfp_arl_en=0", b"bc_mc_to_cpu=1",
    ],
    "p225a": [
        b"arl_learn=1", b"arl_age_sec=300", b"bridge_iso_map=0x3f",
        b"bridge_lan_only=0", b"arl_bridge_sync=1", b"arl_fdb_sync=1",
        b"sfp_bridge_hash=0", b"sfp_arl_en=1", b"bc_mc_to_cpu=1",
    ],
}

def sha(b):
    return hashlib.sha256(b).hexdigest()


def atomic_write(path, data, mode=0o644):
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp = tempfile.mkstemp(prefix=path.name + ".", suffix=".tmp", dir=str(path.parent))
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data); f.flush(); os.fsync(f.fileno())
        os.chmod(tmp, mode); os.replace(tmp, path)
    except Exception:
        try: os.unlink(tmp)
        except OSError: pass
        raise


def build_one(tag, overlay_dir, out_elf, out_dtb,
              base_prefix, base_payload, entries, raw_end, raw_size, stored, by, real):
    mods_file = overlay_dir / MODS_NAME
    if not mods_file.is_file():
        raise R.RepackError(f"{tag}: {mods_file} missing")
    mods_data = mods_file.read_bytes()
    if b"pon_mode=ae10 pon_laser=1" not in mods_data or b"sfp_dp=1" not in mods_data:
        raise R.RepackError(f"{tag}: overlay missing pon/sfp stack params")
    for need in BASE_PARAMS:
        if need not in mods_data:
            raise R.RepackError(f"{tag}: overlay missing {need.decode()}")
    for need in WANT[tag]:
        if need not in mods_data:
            raise R.RepackError(f"{tag}: variant params missing {need.decode()}")
    p224l_mods = (HERE / "p224l_overlay" / MODS_NAME).read_bytes()
    p224s_mods = (HERE / "p224s_overlay" / MODS_NAME).read_bytes()
    if tag == "p225":
        if mods_data != p224l_mods:
            raise R.RepackError("p225: overlay is not byte-identical to p224l overlay")
    elif tag == "p225s":
        if mods_data != p224s_mods:
            raise R.RepackError("p225s: overlay is not byte-identical to p224s overlay")
    elif tag == "p225h":
        want_mods = p224l_mods.replace(b"sfp_bridge_hash=0 sfp_arl_en=0",
                                       b"sfp_bridge_hash=1 sfp_arl_en=0")
        if want_mods == p224l_mods or mods_data != want_mods:
            raise R.RepackError("p225h: overlay differs from p224l by more than sfp_bridge_hash=1")
    elif tag == "p225a":
        want_mods = p224l_mods.replace(b"sfp_bridge_hash=0 sfp_arl_en=0",
                                       b"sfp_bridge_hash=0 sfp_arl_en=1")
        if want_mods == p224l_mods or mods_data != want_mods:
            raise R.RepackError("p225a: overlay differs from p224l by more than sfp_arl_en=1")
    if out_elf.exists() or out_dtb.exists():
        raise R.RepackError(f"{tag}: output exists, refusing to overwrite: {out_elf}")

    if tag in ("p225h", "p225a"):
        ko_path, ko_sha = P224_KO, P224_KO_SHA
        ko_note = "p224 ko reused (no ko rebuild)"
    else:
        ko_path, ko_sha = P225_KO, P225_KO_SHA
        ko_note = "p225 ko"
    ko_x = ko_path.read_bytes()
    if sha(ko_x) != ko_sha:
        raise R.RepackError(f"{tag}: {ko_path.name} sha mismatch")
    new_data = {MODS_NAME: mods_data, KO_X_NAME: ko_x}

    print(f"==== {tag}: overlay {overlay_dir.name}/{MODS_NAME} {len(mods_data)} B sha256={sha(mods_data)}")
    for ln in mods_data.decode().splitlines():
        if "xrdp_m3_probe" in ln:
            print(f"       {ln.strip()}")
    print(f"     input xrdp {ko_path.name} [{ko_note}] {len(ko_x)} B sha256={sha(ko_x)}")

    max_ino = max(e.fields[0] for e in real)
    now = int(HERE.stat().st_mtime)
    replaced = {}
    nxt = max_ino + 1
    for name, data in new_data.items():
        e = by[name]
        fields = list(e.fields)
        fields[0] = nxt; nxt += 1; fields[5] = now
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
    if sha(dtb) != BASE_DTB_SHA:
        raise R.RepackError("base dtb sha mismatch")
    atomic_write(out_elf, out); atomic_write(out_dtb, dtb)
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
    if rpl[rby[MODS_NAME].data_start:rby[MODS_NAME].data_end] != mods_data:
        raise R.RepackError(f"{tag}: embedded 60-xrdp-m3 readback mismatch")
    got_ko = rpl[rby[KO_X_NAME].data_start:rby[KO_X_NAME].data_end]
    if got_ko != ko_x:
        raise R.RepackError(f"{tag}: embedded xrdp ko readback mismatch")
    board_net = rby["etc/board.d/02_network"]
    if rpl[board_net.data_start:board_net.data_end] != \
       (HERE / "p190_overlay" / "etc/board.d/02_network").read_bytes():
        raise R.RepackError(f"{tag}: 02_network differs from p190_overlay")

    print(f"     OUT {out_elf.name}: {len(out)} B md5={hashlib.md5(out).hexdigest()} sha256={sha(out)}")
    print(f"     OUT {out_dtb.name}: {len(dtb)} B md5={hashlib.md5(dtb).hexdigest()} sha256={sha(dtb)}")
    print(f"     entries={len(ge)} real={len(greal)} raw={g_raw_size} padded={g_stored} slack={R.CAPACITY - g_stored}")
    print(f"     replaced {MODS_NAME}: {by[MODS_NAME].size} -> {gby[MODS_NAME].size} sha256={sha(mods_data)}")
    print(f"     embedded {KO_X_NAME}: {len(got_ko)} B sha256={sha(got_ko)}")
    print(f"     raw/padded/slack: raw={g_raw_size} padded={g_stored} slack={R.CAPACITY - g_stored}")


def main():
    for name, want in EXPECT.items():
        p = (HERE / name).resolve()
        if not p.is_file() or sha(p.read_bytes()) != want:
            raise R.RepackError(f"source/earlier image changed/missing: {name}")
    base_prefix, base_payload = R.load_payload(BASE_ELF)
    entries, raw_end, raw_size, stored = R.inspect_archive(base_payload, str(BASE_ELF))
    real = [e for e in entries if e.name != R.TRAILER]
    by = {e.name: e for e in real}
    base_mods = base_payload[by[MODS_NAME].data_start:by[MODS_NAME].data_end]
    if base_mods != (HERE / "p223_overlay" / MODS_NAME).read_bytes():
        raise R.RepackError("base k618p223.elf 60-xrdp-m3 differs from p223_overlay")
    base_ko = base_payload[by[KO_X_NAME].data_start:by[KO_X_NAME].data_end]
    if sha(base_ko) != P223_KO_SHA:
        raise R.RepackError("base k618p223.elf embedded xrdp ko differs from p223 ko")
    print(f"==== base {BASE_ELF.name}: {len(base_prefix) + len(base_payload)} B sha256={sha(BASE_ELF.read_bytes())}")
    print(f"     entries={len(entries)} real={len(real)} raw={raw_size} padded={stored} slack={R.CAPACITY - stored}")
    only = set(sys.argv[1:])
    if only - {j[0] for j in JOBS}:
        raise R.RepackError(f"unknown tags: {sorted(only - {j[0] for j in JOBS})}")
    for tag, ov, out_elf, out_dtb in JOBS:
        if only and tag not in only:
            continue
        build_one(tag, ov, out_elf, out_dtb,
                  base_prefix, base_payload, entries, raw_end, raw_size, stored, by, real)
    for name, want in EXPECT.items():
        if sha((HERE / name).resolve().read_bytes()) != want:
            raise R.RepackError(f"earlier image changed after build: {name}")
    print("\np225_build.py OK: k618p225 + k618p225s (p225 ko) + k618p225h + k618p225a (p224 ko) ELF+DTB")


if __name__ == "__main__":
    try:
        sys.exit(main())
    except R.RepackError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)
