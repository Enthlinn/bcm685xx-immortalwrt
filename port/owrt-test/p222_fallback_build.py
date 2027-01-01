#!/usr/bin/env python3
"""p222_fallback_build.py -- overlay-only fallback build for route C p222.

Takes k618p222.elf (default service + xrdp_m3_probe.ko unchanged), rewrites ONLY
etc/modules.d/60-xrdp-m3 replacing exactly `arl_learn=1` with `arl_learn=0`,
and writes k618p222c0.elf + k618p222c0.dtb.  No kernel/module rebuild.
The embedded overlay and ko sha are verified; outputs are refused if present.
"""
import argparse, hashlib, os, re, shutil, sys, tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
try:
    import repack_m3 as R
except Exception as exc:
    print("ERROR: cannot import repack_m3:", exc, file=sys.stderr)
    sys.exit(2)

MODS_NAME = "etc/modules.d/60-xrdp-m3"
KO_NAME = "lib/modules/6.18.69/xrdp_m3_probe.ko"
TFT = Path("/mnt/c/tftproot")


def sha(b):
    return hashlib.sha256(b).hexdigest()


def md5(b):
    return hashlib.md5(b).hexdigest()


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
    ap = argparse.ArgumentParser()
    ap.add_argument("--base-elf", default="")
    ap.add_argument("--base-dtb", default="")
    ap.add_argument("--expect-md5", default="")
    ap.add_argument("--expect-dtb-md5", default="")
    ap.add_argument("--out-dir", default=str(HERE))
    ap.add_argument("--install", action="store_true", help="copy output to /mnt/c/tftproot")
    ap.add_argument("--force", action="store_true")
    args = ap.parse_args()
    base_elf = Path(args.base_elf) if args.base_elf else None
    base_dtb = Path(args.base_dtb) if args.base_dtb else None
    if base_elf is None:
        for cand in (TFT / "k618p222.elf", HERE / "k618p222.elf"):
            if cand.exists():
                base_elf = cand
                break
        if base_elf is None:
            raise R.RepackError("k618p222.elf not found (pass --base-elf)")
    if base_dtb is None:
        for cand in (base_elf.with_suffix(".dtb"), TFT / "k618p222.dtb", TFT / "k618p218f.dtb"):
            if cand.exists():
                base_dtb = cand
                break
        if base_dtb is None:
            raise R.RepackError("k618p222.dtb not found (pass --base-dtb)")
    base_bytes = base_elf.read_bytes()
    dtb = base_dtb.read_bytes()
    print(f"base_elf={base_elf} md5={md5(base_bytes)} sha256={sha(base_bytes)} size={len(base_bytes)}")
    print(f"base_dtb={base_dtb} md5={md5(dtb)} sha256={sha(dtb)} size={len(dtb)}")
    if args.expect_md5 and md5(base_bytes) != args.expect_md5.lower():
        raise R.RepackError(f"base ELF md5 mismatch: want {args.expect_md5} got {md5(base_bytes)}")
    if args.expect_dtb_md5 and md5(dtb) != args.expect_dtb_md5.lower():
        raise R.RepackError(f"base DTB md5 mismatch: want {args.expect_dtb_md5} got {md5(dtb)}")
    prefix, payload = R.load_payload(base_elf)
    entries, raw_end, raw_size, stored = R.inspect_archive(payload, str(base_elf))
    real = [e for e in entries if e.name != R.TRAILER]
    by = {e.name: e for e in real}
    for need in (MODS_NAME, KO_NAME):
        if need not in by:
            raise R.RepackError(f"base ELF missing cpio entry {need}")
    mods = payload[by[MODS_NAME].data_start:by[MODS_NAME].data_end]
    if b"xrdp_m3_probe" not in mods:
        raise R.RepackError("embedded overlay has no xrdp_m3_probe line")
    new_mods, n = re.subn(rb"(?<!\S)arl_learn=1(?!\S)", b"arl_learn=0", mods)
    if n != 1:
        raise R.RepackError(f"expected exactly one arl_learn=1 in overlay, found {n}; overlay:\n{mods.decode('utf-8','replace')}")
    if b"bridge_iso_map=0x3f" not in new_mods:
        print("WARN: bridge_iso_map=0x3f not present in overlay (record actual line)")
    ko_sha_before = sha(payload[by[KO_NAME].data_start:by[KO_NAME].data_end])
    print("overlay before:", mods.decode("utf-8", "replace").strip())
    print("overlay after :", new_mods.decode("utf-8", "replace").strip())
    print(f"ko sha256 (unchanged required): {ko_sha_before}")
    out_dir = Path(args.out_dir)
    out_elf = out_dir / "k618p222c0.elf"
    out_dtb = out_dir / "k618p222c0.dtb"
    for p in (out_elf, out_dtb):
        if p.exists() and not args.force:
            raise R.RepackError(f"output exists: {p} (pass --force to overwrite)")
    if args.install:
        for name in ("k618p222c0.elf", "k618p222c0.dtb"):
            tp = TFT / name
            if tp.exists() and not args.force:
                raise R.RepackError(f"tftproot target exists: {tp} (pass --force to overwrite)")
    max_ino = max(e.fields[0] for e in real)
    now = int(os.stat(base_elf).st_mtime)
    e = by[MODS_NAME]
    fields = list(e.fields)
    fields[0] = max_ino + 1
    fields[5] = now
    raw = R.build_entry(MODS_NAME, new_mods, template_fields=fields)
    parts = [raw if ent.name == MODS_NAME else ent.raw for ent in entries if ent.name != R.TRAILER]
    parts.append(entries[-1].raw)
    new_archive = b"".join(parts)
    new_size = R.align512(len(new_archive))
    if new_size > R.CAPACITY:
        raise R.RepackError("new cpio archive exceeds embedded capacity")
    gap = R.SIZE_OFF - (R.CPIO_START + new_size)
    if gap < 0:
        raise R.RepackError("negative gap before cpio size field")
    new_payload = (payload[:R.CPIO_START] + new_archive + b"\x00" * (new_size - len(new_archive))
                   + b"\x00" * gap + new_size.to_bytes(R.SIZE_FIELD_LEN, "little")
                   + payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:])
    if len(new_payload) != len(payload):
        raise R.RepackError("payload length changed")
    out = prefix + new_payload
    ge, _, _, g_stored = R.inspect_archive(new_payload, "k618p222c0")
    greal = [x for x in ge if x.name != R.TRAILER]
    gby = {x.name: x for x in greal}
    if len(ge) != len(entries) or len(greal) != len(real) or g_stored != new_size:
        raise R.RepackError("entry count/size mismatch after repack")
    for ent in real:
        if ent.name == MODS_NAME:
            continue
        if gby[ent.name].raw != ent.raw or gby[ent.name].fields != ent.fields:
            raise R.RepackError(f"retained entry changed: {ent.name!r}")
    g = gby[MODS_NAME]
    if g.raw != raw or g.size != len(new_mods) or sha(new_payload[g.data_start:g.data_end]) != sha(new_mods):
        raise R.RepackError("overlay readback mismatch")
    if sha(new_payload[gby[KO_NAME].data_start:gby[KO_NAME].data_end]) != ko_sha_before:
        raise R.RepackError("ko bytes changed unexpectedly")
    atomic_write(out_elf, out)
    atomic_write(out_dtb, dtb)
    print(f"OUT_ELF={out_elf} md5={md5(out)} sha256={sha(out)} size={len(out)}")
    print(f"OUT_DTB={out_dtb} md5={md5(dtb)} sha256={sha(dtb)} size={len(dtb)}")
    print(f"  entries={len(greal)} new_archive_size={new_size} ko_sha_unchanged={ko_sha_before}")
    if args.install:
        for name in ("k618p222c0.elf", "k618p222c0.dtb"):
            src = out_dir / name
            dst = TFT / name
            shutil.copy2(src, dst)
            print(f"INSTALLED {dst} md5={md5(dst.read_bytes())}")


if __name__ == "__main__":
    try:
        main()
    except R.RepackError as exc:
        print("ERROR:", exc, file=sys.stderr)
        sys.exit(1)
    except Exception as exc:
        print("FATAL:", repr(exc), file=sys.stderr)
        sys.exit(2)
