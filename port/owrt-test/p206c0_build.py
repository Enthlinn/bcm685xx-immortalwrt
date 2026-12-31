#!/usr/bin/env python3
"""p206c0_build.py -- overlay-only repack of k618p206.elf (NO driver/ko rebuild).
Only changes etc/modules.d/60-xrdp-m3 to p206b0 overlay (bridge_iso_map=0)."""
import hashlib, os, sys, tempfile
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import repack_m3 as R
BASE_ELF = HERE / "k618p206.elf"
BASE_DTB = HERE / "k618p206.dtb"
BASE_ELF_SHA = "a74149907e10338d2df71cc209215e74e4a794e7c59760b26a931c6604a8989f"
BASE_DTB_SHA = "910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5"
MODS_NAME = "etc/modules.d/60-xrdp-m3"
KO_X_NAME = "lib/modules/6.18.69/xrdp_m3_probe.ko"
BASE_MODS_SHA = "5fedb8aae6dac49a26af8e976e2e94ad3dabee8102393daae359eecfa09267d9"
def sha(b): return hashlib.sha256(b).hexdigest()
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
def main():
    if sha(BASE_ELF.read_bytes()) != BASE_ELF_SHA: raise R.RepackError("base ELF sha mismatch")
    dtb = BASE_DTB.read_bytes()
    if sha(dtb) != BASE_DTB_SHA: raise R.RepackError("base DTB sha mismatch")
    base_prefix, base_payload = R.load_payload(BASE_ELF)
    entries, raw_end, raw_size, stored = R.inspect_archive(base_payload, str(BASE_ELF))
    real = [e for e in entries if e.name != R.TRAILER]
    by = {e.name: e for e in real}
    if sha(base_payload[by[MODS_NAME].data_start:by[MODS_NAME].data_end]) != BASE_MODS_SHA:
        raise R.RepackError("base embedded overlay differs from p206 overlay")
    mods_data = (HERE / "p206c0_overlay" / MODS_NAME).read_bytes()
    if b"arl_learn=0 " not in mods_data: raise R.RepackError("overlay missing arl_learn=0")
    out_elf = HERE / "k618p206c0.elf"; out_dtb = HERE / "k618p206c0.dtb"
    if out_elf.exists() or out_dtb.exists(): raise R.RepackError("output exists")
    max_ino = max(e.fields[0] for e in real); now = int(HERE.stat().st_mtime)
    e = by[MODS_NAME]; fields = list(e.fields); fields[0] = max_ino + 1; fields[5] = now
    raw = R.build_entry(MODS_NAME, mods_data, template_fields=fields)
    parts = [raw if ent.name == MODS_NAME else ent.raw for ent in entries if ent.name != R.TRAILER]
    parts.append(entries[-1].raw)
    new_archive = b"".join(parts); new_size = R.align512(len(new_archive))
    if new_size > R.CAPACITY: raise R.RepackError("archive too large")
    gap = R.SIZE_OFF - (R.CPIO_START + new_size)
    if gap < 0: raise R.RepackError("negative gap")
    payload = (base_payload[:R.CPIO_START] + new_archive + b"\x00"*(new_size-len(new_archive)) + b"\x00"*gap + new_size.to_bytes(R.SIZE_FIELD_LEN,"little") + base_payload[R.SIZE_OFF+R.SIZE_FIELD_LEN:])
    if len(payload) != len(base_payload): raise R.RepackError("payload length changed")
    out = base_prefix + payload
    ge, _, _, g_stored = R.inspect_archive(payload, "p206b0")
    greal = [x for x in ge if x.name != R.TRAILER]; gby = {x.name: x for x in greal}
    if len(ge) != len(entries) or len(greal) != len(real) or g_stored != new_size: raise R.RepackError("entry/size mismatch")
    for ent in real:
        if ent.name == MODS_NAME: continue
        if gby[ent.name].raw != ent.raw or gby[ent.name].fields != ent.fields: raise R.RepackError(f"retained entry changed {ent.name!r}")
    g = gby[MODS_NAME]
    if g.raw != raw or g.size != len(mods_data) or sha(payload[g.data_start:g.data_end]) != sha(mods_data): raise R.RepackError("overlay readback mismatch")
    atomic_write(out_elf, out); atomic_write(out_dtb, dtb)
    print(f"p206b0: {out_elf.name} {len(out)} B md5={hashlib.md5(out).hexdigest()} sha256={sha(out)}")
    print(f"  base ko sha unchanged={sha(payload[gby[KO_X_NAME].data_start:gby[KO_X_NAME].data_end])}")
    print(f"  overlay sha={sha(mods_data)} {len(mods_data)} B; {out_dtb.name} md5={hashlib.md5(dtb).hexdigest()}")
    for ln in mods_data.decode().splitlines():
        if "xrdp_m3_probe" in ln: print("  " + ln.strip())
if __name__ == "__main__":
    try: main()
    except R.RepackError as exc:
        print("ERROR:", exc, file=sys.stderr); sys.exit(1)
