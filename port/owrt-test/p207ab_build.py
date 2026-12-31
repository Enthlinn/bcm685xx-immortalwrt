#!/usr/bin/env python3
"""p207ab_build.py -- overlay-only repack of k618p207.elf (NO driver/ko rebuild).

Base ELF = k618p207.elf (p207 ko embedded, raw-identical). Only replaces
etc/modules.d/60-xrdp-m3 with p207a/p207b/p207c overlays; DTB copied from p207.
Outputs k618p207a/b/c.{elf,dtb}; refuses to overwrite existing outputs.
"""
import hashlib
import os
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import repack_m3 as R  # noqa: E402

BASE_ELF = HERE / "k618p207.elf"
BASE_DTB = HERE / "k618p207.dtb"
BASE_ELF_SHA = "aa03d8134ec92108b19897939f9fb6ac4de9cf1c49c8fe05ffe02bfbf0712093"
BASE_DTB_SHA = "910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5"
MODS_NAME = "etc/modules.d/60-xrdp-m3"
KO_X_NAME = "lib/modules/6.18.69/xrdp_m3_probe.ko"
P207_KO_SHA = "0b3b2812d66a911099f7951728d15e1c7bf554d0e6b2d42ed6ef989625b60a6b"
P207_MODS_SHA = "7c2fc33c4bdae870061bfedc136b02e1b4b16ed6242b781050257c2752d58841"

JOBS = [
    ("p207a", HERE / "p207a_overlay"),
    ("p207b", HERE / "p207b_overlay"),
    ("p207c", HERE / "p207c_overlay"),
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


def main():
    if sha(BASE_ELF.read_bytes()) != BASE_ELF_SHA:
        raise R.RepackError("base k618p207.elf sha mismatch")
    dtb = BASE_DTB.read_bytes()
    if sha(dtb) != BASE_DTB_SHA:
        raise R.RepackError("base k618p207.dtb sha mismatch")
    base_prefix, base_payload = R.load_payload(BASE_ELF)
    entries, raw_end, raw_size, stored = R.inspect_archive(base_payload, str(BASE_ELF))
    real = [e for e in entries if e.name != R.TRAILER]
    by = {e.name: e for e in real}
    base_mods = base_payload[by[MODS_NAME].data_start:by[MODS_NAME].data_end]
    if sha(base_mods) != P207_MODS_SHA:
        raise R.RepackError("base embedded overlay differs from p207")
    base_ko = base_payload[by[KO_X_NAME].data_start:by[KO_X_NAME].data_end]
    if sha(base_ko) != P207_KO_SHA:
        raise R.RepackError("base embedded ko is not p207 ko")
    print(f"base {BASE_ELF.name}: {len(base_prefix) + len(base_payload)} B sha256={BASE_ELF_SHA} ko_sha={P207_KO_SHA}")
    for tag, ovdir in JOBS:
        out_elf = HERE / f"k618{tag}.elf"
        out_dtb = HERE / f"k618{tag}.dtb"
        if out_elf.exists() or out_dtb.exists():
            raise R.RepackError(f"{tag}: output exists, refusing to overwrite")
        mods_file = ovdir / MODS_NAME
        mods_data = mods_file.read_bytes()
        if b"e5_enable=1" not in mods_data or b"tx_qos_map=1" not in mods_data:
            raise R.RepackError(f"{tag}: overlay missing e5_enable/tx_qos_map")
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
        ge, _, _, g_stored = R.inspect_archive(payload, tag)
        greal = [x for x in ge if x.name != R.TRAILER]
        gby = {x.name: x for x in greal}
        if len(ge) != len(entries) or len(greal) != len(real) or g_stored != new_size:
            raise R.RepackError(f"{tag}: entry/size mismatch")
        for ent in real:
            if ent.name == MODS_NAME:
                continue
            if gby[ent.name].raw != ent.raw or gby[ent.name].fields != ent.fields:
                raise R.RepackError(f"{tag}: retained entry changed {ent.name!r}")
        g = gby[MODS_NAME]
        if g.raw != raw or g.size != len(mods_data) or sha(payload[g.data_start:g.data_end]) != sha(mods_data):
            raise R.RepackError(f"{tag}: replaced overlay mismatch")
        if sha(payload[gby[KO_X_NAME].data_start:gby[KO_X_NAME].data_end]) != P207_KO_SHA:
            raise R.RepackError(f"{tag}: embedded p207 ko changed")
        atomic_write(out_elf, out)
        atomic_write(out_dtb, dtb)
        # readback
        rp, rpl = R.load_payload(out_elf)
        re_, _, _, _ = R.inspect_archive(rpl, str(out_elf))
        rby = {x.name: x for x in re_ if x.name != R.TRAILER}
        if rp != base_prefix or rpl[rby[MODS_NAME].data_start:rby[MODS_NAME].data_end] != mods_data:
            raise R.RepackError(f"{tag}: readback mismatch")
        print(f"{tag}: {out_elf.name} {len(out)} B md5={hashlib.md5(out).hexdigest()} sha256={sha(out)} "
              f"overlay_sha={sha(mods_data)} overlay={len(mods_data)} B")
        print(f"     {out_dtb.name}: {len(dtb)} B md5={hashlib.md5(dtb).hexdigest()} sha256={sha(dtb)}")
        for ln in mods_data.decode().splitlines():
            if "xrdp_m3_probe" in ln:
                print(f"     {ln.strip()}")
    print("\np207ab_build.py OK (overlay-only repack; driver/ko untouched)")


if __name__ == "__main__":
    try:
        main()
    except R.RepackError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)
