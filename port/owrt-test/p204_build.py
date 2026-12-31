#!/usr/bin/env python3
"""p204_build.py -- BGW320-505 M8 p204 M2 E1/E2/E3/E3b spike (+ p203a aging image).

Base ELF = k618p203.elf (p203 M1 L2 learn/aging built on p201 SFP stack).
Replaced entries (each output ELF):
  p203a : xrdp_m3_probe.ko (p204 ko; M2/E3b all off) + 60-xrdp-m3
          (p203 params + arl_age_sec=30 bridge_iso_map=0 def_flow_mode=0 ffc=0)
          for the 30 s aging experiment; adds runtime arl_dump debugfs.
  p204  : xrdp_m3_probe.ko (p204 M2 diagnostics+E3b) + 60-xrdp-m3
          (p203 params + bridge_iso_map=0x3f def_flow_mode=0 ffc=0)
  p204e2: same p204 ko + 60-xrdp-m3 (..., ffc=1 def_flow_mode=1 def_flow_sel=295)
  p204b0: same p204 ko + 60-xrdp-m3 (..., bridge_iso_map=0 def_flow_mode=0 ffc=0)
All retained entries (p198 bcm_support_probe.ko, p191 bcm_lport_phys.ko,
board/network config, dhd, etc.) must stay raw-identical to base k618p203.elf.
DTB = k618p190/p201 dtb (sha256 910816d4...29c5), copied to k618p204*.dtb and
k618p203a.dtb.
Refuses to overwrite existing outputs; readback-verifies all replacements.
"""
import hashlib
import os
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import repack_m3 as R  # noqa: E402

KO_X_NAME = "lib/modules/6.18.69/xrdp_m3_probe.ko"
MODS_NAME = "etc/modules.d/60-xrdp-m3"
BASE_ELF = HERE / "k618p203.elf"
BASE_DTB = HERE / "k618p203.dtb"
BASE_ELF_SHA = "cdc3f61cb8b80e25a9f7b1e80fd8298a28a1c55e775c86be5e4a7f059dd29223"
BASE_DTB_SHA = "910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5"
P203_KO = HERE.parent / "xrdp" / "xrdp_m3_probe.p203.ko"
P203_KO_SHA = "4c4a30090d6e491c32e4eeb30519489273d09c536874edb997dece5ff1af7ad4"
P204_KO = HERE.parent / "xrdp" / "xrdp_m3_probe.p204.ko"
P204_KO_SHA = "5c1cce7573f8118c0cf42e9a0ac370bd1bfb59a79bfe24326e99af1db0b9b737"

# (tag, overlay_dir, replace_xrdp, xrdp_ko_path, out_elf, out_dtb)
JOBS = [
    ("p203a", HERE / "p203a_overlay", True, P204_KO, HERE / "k618p203a.elf", HERE / "k618p203a.dtb"),
    ("p204", HERE / "p204_overlay", True, P204_KO, HERE / "k618p204.elf", HERE / "k618p204.dtb"),
    ("p204e2", HERE / "p204e2_overlay", True, P204_KO, HERE / "k618p204e2.elf", HERE / "k618p204e2.dtb"),
    ("p204b0", HERE / "p204b0_overlay", True, P204_KO, HERE / "k618p204b0.elf", HERE / "k618p204b0.dtb"),
]

EXPECT = {
    "k618p190.elf": "9ebb17358d7ab3338b52a0eae065561bd59a1696c499628b3519cedbd960a66f",
    "k618p190.dtb": BASE_DTB_SHA,
    "k618p201.elf": "b9d32506415ddea8d1130684c825eb8176707680d218ec96f1c93e6de1ff10d3",
    "k618p201.dtb": BASE_DTB_SHA,
    "k618p203.elf": BASE_ELF_SHA,
    "k618p203.dtb": BASE_DTB_SHA,
    "../support/bcm_support_probe.p198.ko": "ff01d1094b7bf98931fefb77ebbd2381f7a9adf04eb602ecf42320f2dbba50db",
    "bcm_lport_phys.p191.ko": "ab17a5c4b8701a276072c271fda3a61b740975ba6512d23928f67cb21c55ba4a",
    "../xrdp/xrdp_m3_probe.p203.ko": P203_KO_SHA,
    "../xrdp/xrdp_m3_probe.p204.ko": P204_KO_SHA,
}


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


def build_one(tag, overlay_dir, replace_xrdp, ko_x_path, out_elf, out_dtb,
              base_prefix, base_payload, entries, raw_end, raw_size, stored, by, real):
    mods_file = overlay_dir / MODS_NAME
    if not mods_file.is_file():
        raise R.RepackError(f"{tag}: {mods_file} missing")
    mods_data = mods_file.read_bytes()
    if b"pon_mode=ae10 pon_laser=1" not in mods_data or b"arl_learn=1" not in mods_data:
        raise R.RepackError(f"{tag}: overlay missing p201 stack/arl_learn params")
    if tag == "p203a" and (b"arl_age_sec=30" not in mods_data or
                           b"bridge_iso_map=0" not in mods_data or
                           b"def_flow_mode=0" not in mods_data or
                           b"ffc=0" not in mods_data):
        raise R.RepackError("p203a: overlay missing arl_age_sec=30/bridge_iso_map=0/def_flow_mode=0/ffc=0")
    if tag in ("p204", "p204b0") and (b"def_flow_mode=0" not in mods_data or
                                     b"ffc=0" not in mods_data or
                                     b"bridge_iso_map=" not in mods_data):
        raise R.RepackError(f"{tag}: overlay missing def_flow_mode=0/ffc=0/bridge_iso_map")
    if tag == "p204e2" and (b"ffc=1" not in mods_data or
                            b"def_flow_mode=1" not in mods_data or
                            b"def_flow_sel=295" not in mods_data):
        raise R.RepackError("p204e2: overlay missing ffc=1/def_flow_mode=1/def_flow_sel=295")
    if out_elf.exists() or out_dtb.exists():
        raise R.RepackError(f"{tag}: output exists, refusing to overwrite: {out_elf}")

    new_data = {MODS_NAME: mods_data}
    if replace_xrdp:
        ko_x = ko_x_path.read_bytes()
        if sha(ko_x) != P204_KO_SHA:
            raise R.RepackError(f"{tag}: p204 ko sha mismatch")
        new_data[KO_X_NAME] = ko_x
    else:
        ko_x = None

    print(f"==== {tag}: overlay {overlay_dir.name}/{MODS_NAME} {len(mods_data)} B sha256={sha(mods_data)}")
    for ln in mods_data.decode().splitlines():
        if "xrdp_m3_probe" in ln:
            print(f"       {ln.strip()}")
    if replace_xrdp:
        print(f"     input xrdp {ko_x_path.name} {len(ko_x)} B sha256={sha(ko_x)}")

    max_ino = max(e.fields[0] for e in real)
    now = int(HERE.stat().st_mtime)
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
    if rpl[rby[MODS_NAME].data_start:rby[MODS_NAME].data_end] != mods_data:
        raise R.RepackError(f"{tag}: embedded 60-xrdp-m3 readback mismatch")
    got_ko = rpl[rby[KO_X_NAME].data_start:rby[KO_X_NAME].data_end]
    want_ko = ko_x if replace_xrdp else P203_KO.read_bytes()
    if got_ko != want_ko:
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
            raise R.RepackError(f"earlier image/ko changed/missing: {name}")
    base_prefix, base_payload = R.load_payload(BASE_ELF)
    entries, raw_end, raw_size, stored = R.inspect_archive(base_payload, str(BASE_ELF))
    real = [e for e in entries if e.name != R.TRAILER]
    by = {e.name: e for e in real}
    base_mods = base_payload[by[MODS_NAME].data_start:by[MODS_NAME].data_end]
    if base_mods != (HERE / "p203_overlay" / MODS_NAME).read_bytes():
        raise R.RepackError("base k618p203.elf 60-xrdp-m3 differs from p203_overlay")
    base_ko = base_payload[by[KO_X_NAME].data_start:by[KO_X_NAME].data_end]
    if sha(base_ko) != P203_KO_SHA:
        raise R.RepackError("base k618p203.elf embedded xrdp ko differs from p203 ko")
    print(f"==== base {BASE_ELF.name}: {len(base_prefix) + len(base_payload)} B sha256={sha(BASE_ELF.read_bytes())}")
    print(f"     entries={len(entries)} real={len(real)} raw={raw_size} padded={stored} slack={R.CAPACITY - stored}")
    for tag, ov, replace_xrdp, ko_x_path, out_elf, out_dtb in JOBS:
        build_one(tag, ov, replace_xrdp, ko_x_path, out_elf, out_dtb,
                  base_prefix, base_payload, entries, raw_end, raw_size, stored, by, real)
    for name, want in EXPECT.items():
        if sha((HERE / name).resolve().read_bytes()) != want:
            raise R.RepackError(f"earlier image changed after build: {name}")
    print("\np204_build.py OK: k618p203a/p204/p204e2/p204b0 ELF+DTB (base p203 untouched)")


if __name__ == "__main__":
    try:
        sys.exit(main())
    except R.RepackError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)
