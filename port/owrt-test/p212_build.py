#!/usr/bin/env python3
"""p212_build.py -- BGW320-505 M8 p212 pure overlay A/B experiments (p211 ko/base unchanged).

Base ELF = k618p211.elf (md5 dc31111d..., sha256 fa89d51b...), DTB sha256 910816d4...
Only etc/modules.d/60-xrdp-m3 is replaced; embedded p211 ko and all other entries
stay raw-identical. Four variants:
  p212d0 : e5_to_lan=0 e5_tx_flow=0  (ctx[342]=0 -> TX_FLOW[0] valid/qptr=32)
  p212d1 : e5_to_lan=0 e5_tx_flow=2  (control: 0x0200 clear bits9..30 -> 0)
  p212b  : e5_actions=2              (POLICER action bit)
  p212c  : e5_actions=8              (SPDSVC action bit)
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
BASE_ELF = HERE / "k618p211.elf"
BASE_DTB = HERE / "k618p211.dtb"
BASE_ELF_SHA = "fa89d51bcec47308747ddb7028f51a2b1edeee200495089e0b0f616037ca3067"
BASE_DTB_SHA = "910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5"
P211_KO_SHA = "8fa6098e9bc280aad08d34d279082f9788eae8ca672469178da6b4879d3c9bc9"
P210_OVERLAY = HERE / "p210_overlay" / MODS_NAME

JOBS = [
    ("d0", HERE / "p212_overlay_d0", HERE / "k618p212d0.elf", HERE / "k618p212d0.dtb"),
    ("d1", HERE / "p212_overlay_d1", HERE / "k618p212d1.elf", HERE / "k618p212d1.dtb"),
    ("b",  HERE / "p212_overlay_b",  HERE / "k618p212b.elf",  HERE / "k618p212b.dtb"),
    ("c",  HERE / "p212_overlay_c",  HERE / "k618p212c.elf",  HERE / "k618p212c.dtb"),
]
EXPECT_NEED = {
    "d0": (b"e5_to_lan=0", b"e5_tx_flow=0"),
    "d1": (b"e5_to_lan=0", b"e5_tx_flow=2"),
    "b": (b"e5_actions=2",),
    "c": (b"e5_actions=8",),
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


def build_one(tag, ov_dir, out_elf, out_dtb, base_prefix, base_payload,
              entries, real, by):
    mods_file = ov_dir / MODS_NAME
    if not mods_file.is_file():
        raise R.RepackError(f"{tag}: {mods_file} missing")
    mods_data = mods_file.read_bytes()
    for need in EXPECT_NEED[tag]:
        if need not in mods_data:
            raise R.RepackError(f"{tag}: overlay missing {need.decode()}")
    if out_elf.exists() or out_dtb.exists():
        raise R.RepackError(f"{tag}: output exists, refusing to overwrite: {out_elf}")
    print(f"==== p212{tag}: overlay {ov_dir.name}/{MODS_NAME} {len(mods_data)} B sha256={sha(mods_data)}")
    for ln in mods_data.decode().splitlines():
        if ln.startswith("xrdp_m3_probe "):
            print(f"       {ln.strip()}")

    max_ino = max(e.fields[0] for e in real)
    now = int(HERE.stat().st_mtime)
    e = by[MODS_NAME]
    fields = list(e.fields)
    fields[0] = max_ino + 1
    fields[5] = now
    raw = R.build_entry(MODS_NAME, mods_data, template_fields=fields)

    parts = []
    for ent in entries:
        if ent.name == R.TRAILER:
            continue
        parts.append(raw if ent.name == MODS_NAME else ent.raw)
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

    ge, _, g_raw_size, g_stored = R.inspect_archive(payload, tag)
    greal = [x for x in ge if x.name != R.TRAILER]
    gby = {x.name: x for x in greal}
    if len(ge) != len(entries) or len(greal) != len(real):
        raise R.RepackError(f"{tag}: entry count changed")
    for ent in real:
        if ent.name == MODS_NAME:
            continue
        if gby[ent.name].raw != ent.raw or gby[ent.name].fields != ent.fields:
            raise R.RepackError(f"{tag}: retained entry changed {ent.name!r}")
    g = gby[MODS_NAME]
    if g.raw != raw or g.size != len(mods_data):
        raise R.RepackError(f"{tag}: replaced raw/size mismatch")
    if sha(payload[g.data_start:g.data_end]) != sha(mods_data):
        raise R.RepackError(f"{tag}: replaced content mismatch")
    if payload[:R.CPIO_START] != base_payload[:R.CPIO_START] or \
       payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:] != base_payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:]:
        raise R.RepackError(f"{tag}: pre/post payload changed")
    dtb = BASE_DTB.read_bytes()
    if sha(dtb) != BASE_DTB_SHA:
        raise R.RepackError("base dtb sha mismatch")
    atomic_write(out_elf, out)
    atomic_write(out_dtb, dtb)
    rp, rpl = R.load_payload(out_elf)
    re_, _, _, _ = R.inspect_archive(rpl, str(out_elf))
    rby = {x.name: x for x in re_ if x.name != R.TRAILER}
    if rp != base_prefix or len(re_) != len(entries):
        raise R.RepackError(f"{tag}: readback prefix/count mismatch")
    for ent in real:
        if ent.name not in (MODS_NAME, KO_X_NAME) and rby[ent.name].raw != ent.raw:
            raise R.RepackError(f"{tag}: readback retained entry changed {ent.name!r}")
    got_ko = rpl[rby[KO_X_NAME].data_start:rby[KO_X_NAME].data_end]
    if sha(got_ko) != P211_KO_SHA:
        raise R.RepackError(f"{tag}: embedded p211 ko mismatch")
    if rpl[rby[MODS_NAME].data_start:rby[MODS_NAME].data_end] != mods_data:
        raise R.RepackError(f"{tag}: embedded modules readback mismatch")
    print(f"     OUT {out_elf.name}: {len(out)} B md5={hashlib.md5(out).hexdigest()} sha256={sha(out)}")
    print(f"     OUT {out_dtb.name}: {len(dtb)} B md5={hashlib.md5(dtb).hexdigest()} sha256={sha(dtb)}")
    print(f"     entries={len(ge)} real={len(greal)} raw={g_raw_size} padded={g_stored} slack={R.CAPACITY - g_stored}")
    print(f"     replaced {MODS_NAME}: {e.size} -> {g.size} sha256={sha(mods_data)}")
    print(f"     embedded {KO_X_NAME}: {len(got_ko)} B sha256={sha(got_ko)}")


def main():
    for p, want in ((BASE_ELF, BASE_ELF_SHA), (BASE_DTB, BASE_DTB_SHA)):
        if not p.is_file() or sha(p.read_bytes()) != want:
            raise R.RepackError(f"base changed/missing: {p.name}")
    base_prefix, base_payload = R.load_payload(BASE_ELF)
    entries, raw_end, raw_size, stored = R.inspect_archive(base_payload, str(BASE_ELF))
    real = [e for e in entries if e.name != R.TRAILER]
    by = {e.name: e for e in real}
    base_mods = base_payload[by[MODS_NAME].data_start:by[MODS_NAME].data_end]
    if base_mods != P210_OVERLAY.read_bytes():
        raise R.RepackError("base k618p211.elf 60-xrdp-m3 differs from p210_overlay")
    base_ko = base_payload[by[KO_X_NAME].data_start:by[KO_X_NAME].data_end]
    if sha(base_ko) != P211_KO_SHA:
        raise R.RepackError("base k618p211.elf embedded xrdp ko differs from p211 ko")
    print(f"==== base {BASE_ELF.name}: {len(base_prefix) + len(base_payload)} B sha256={sha(BASE_ELF.read_bytes())}")
    print(f"     entries={len(entries)} real={len(real)} raw={raw_size} padded={stored} slack={R.CAPACITY - stored}")
    for job in JOBS:
        build_one(job[0], job[1], job[2], job[3], base_prefix, base_payload,
                  entries, real, by)
    for p, want in ((BASE_ELF, BASE_ELF_SHA), (BASE_DTB, BASE_DTB_SHA)):
        if sha(p.read_bytes()) != want:
            raise R.RepackError(f"base image changed after build: {p.name}")
    print("\np212_build.py OK: 4 p212 overlay variants (base k618p211 untouched)")


if __name__ == "__main__":
    try:
        sys.exit(main())
    except R.RepackError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)
