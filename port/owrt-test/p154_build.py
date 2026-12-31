#!/usr/bin/env python3
"""Build k618p154.elf (COEX E1 lean ELF, plan A) from k618p152.elf.

Read-only import of repack_m3.py helpers; never modifies the base or any
existing p140-p153 artifact. Adds two modules (dhd.ko, gbpmdiag.ko) before
TRAILER!!! and removes the six plan-A entries.
"""
from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import struct
import sys
import tempfile
from pathlib import Path

WORKSPACE = Path("/home/enthlinn/BGW320")
HERE = WORKSPACE / "port/owrt-test"
sys.path.insert(0, str(HERE))
import repack_m3 as R  # noqa: E402  (read-only helper import)

BASE = HERE / "k618p152.elf"
BASE_DTB = HERE / "k618p152.dtb"
OUT_ELF = HERE / "k618p154.elf"
OUT_DTB = HERE / "k618p154.dtb"
TFTP = Path("/mnt/c/tftproot")

REMOVE = [
    "usr/lib/libcrypto.so.3",
    "usr/lib/libssl.so.3",
    "opt/wifi/native/bin/hostapd",
    "opt/wifi/native/bin/wpa_supplicant",
    "opt/wifi/native/bin/hostapd_cli",
    "usr/sbin/dropbear",
]

ADD = [
    ("lib/modules/6.18.69/dhd.ko", WORKSPACE / "immortalwrt/files/lib/modules/6.18.69/dhd.ko",
     WORKSPACE / "immortalwrt/build_dir/target-aarch64_cortex-a53_musl/root-bcm6858/lib/modules/6.18.69/dhd.ko"),
    ("lib/modules/6.18.69/gbpmdiag.ko", WORKSPACE / "immortalwrt/files/lib/modules/6.18.69/gbpmdiag.ko",
     WORKSPACE / "immortalwrt/build_dir/target-aarch64_cortex-a53_musl/root-bcm6858/lib/modules/6.18.69/gbpmdiag.ko"),
]

# Match working p65 / xrdp_m3_probe.ko conventions (mode 0664, mtime fixed).
MODULE_MTIME = 1797328469
MODULE_MODE = 0o100664

EXPECT_SHA = {
    BASE: "0e3747588d0c370dacada62076ea9b40a026d4f14a6ae9c2a04aff347b53faed",
    BASE_DTB: "621fdcc94c82684f4c4a5bf59a97e72b30a73cd6d732ca8e8219a3e54f63cf15",
    ADD[0][1]: "d77e25da021e0cb6df14330953082297db88a59e0c867e15d2c34357a235f7e8",
    ADD[0][2]: "d77e25da021e0cb6df14330953082297db88a59e0c867e15d2c34357a235f7e8",
    ADD[1][1]: "590f1104c5cbc71f0c442e2aa495fc9fddab28c8ca7370b6d59a6b65d42dd3dc",
    ADD[1][2]: "590f1104c5cbc71f0c442e2aa495fc9fddab28c8ca7370b6d59a6b65d42dd3dc",
}

SHRINK_OK = False  # no --force: never overwrite an existing TAG


def atomic_write(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp = tempfile.mkstemp(prefix=path.name + ".", suffix=".tmp", dir=str(path.parent))
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
        os.chmod(tmp, 0o644)
        os.replace(tmp, path)
    except Exception:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()

    # TAG protection: refuse if any p154 output already exists.
    existing = [p for p in [OUT_ELF, OUT_DTB, TFTP / OUT_ELF.name, TFTP / OUT_DTB.name] if p.exists()]
    if existing:
        print("REFUSING: p154 output already exists: " + ", ".join(str(p) for p in existing), file=sys.stderr)
        return 2

    # Verify base + source hashes/consistency.
    for path, want in EXPECT_SHA.items():
        if not path.is_file():
            print(f"MISSING required file: {path}", file=sys.stderr)
            return 2
        got = R.sha256_file(path)
        if got != want:
            print(f"HASH MISMATCH {path}: got {got} want {want}", file=sys.stderr)
            return 2

    base_prefix, base_payload = R.load_payload(BASE)
    base_entries, base_raw_end, base_raw_size, base_stored = R.inspect_archive(base_payload, str(BASE))
    real = [e for e in base_entries if e.name != R.TRAILER]

    # Resolve removals: each must exist exactly once.
    removed = []
    for name in REMOVE:
        hits = [e for e in real if e.name == name]
        if len(hits) != 1:
            print(f"REFUSING: expected exactly 1 entry {name!r}, found {len(hits)}", file=sys.stderr)
            return 2
        removed.append(hits[0])
    removed_idx = {e.index for e in removed}
    if any(e.name in {n for n, _, _ in ADD} for e in real):
        print("REFUSING: one of the added module entries already exists in base", file=sys.stderr)
        return 2

    # Build new entries (unique ino = max+1, max+2).
    max_ino = max(e.fields[0] for e in real)
    new_entries: list[tuple[str, bytes, bytes, bytes]] = []  # name, data, raw, sha
    for i, (dest, src_files, src_build) in enumerate(ADD, start=1):
        data = src_files.read_bytes()
        if data[:4] != b"\x7fELF":
            print(f"REFUSING: {src_files} is not ELF", file=sys.stderr)
            return 2
        sha = R.sha256_bytes(data)
        template = [max_ino + i, MODULE_MODE, 0, 0, 1, MODULE_MTIME, 0, 0, 0, 0, 0, 0, 0]
        raw = R.build_entry(dest, data, template_fields=template)
        new_entries.append((dest, data, raw, sha))

    # Rebuild cpio: kept entries in original order, then new modules, then TRAILER.
    parts: list[bytes] = [e.raw for e in base_entries if e.index not in removed_idx and e.name != R.TRAILER]
    for _, _, raw, _ in new_entries:
        parts.append(raw)
    parts.append(base_entries[-1].raw)
    new_archive = b"".join(parts)
    new_size = R.align512(len(new_archive))
    if new_size > R.CAPACITY:
        print(f"REFUSING: new padded size {new_size} exceeds capacity {R.CAPACITY} by {new_size - R.CAPACITY}", file=sys.stderr)
        return 2
    gap_len = R.SIZE_OFF - (R.CPIO_START + new_size)
    if gap_len < 0:
        print("REFUSING: negative gap", file=sys.stderr)
        return 2

    new_payload = bytearray()
    new_payload += base_payload[:R.CPIO_START]
    new_payload += new_archive
    new_payload += b"\x00" * (new_size - len(new_archive))
    new_payload += b"\x00" * gap_len
    new_payload += struct.pack("<Q", new_size)
    new_payload += base_payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:]
    if len(new_payload) != len(base_payload):
        print("REFUSING: payload length changed", file=sys.stderr)
        return 2
    new_payload_bytes = bytes(new_payload)
    out_data = base_prefix + new_payload_bytes

    # ---- verification (same guarantees as repack_m3.py) ----
    if out_data[:R.ELF_OFF] != base_prefix:
        raise R.RepackError("verification failed: ELF header/prefix changed")
    if new_payload_bytes[:R.CPIO_START] != base_payload[:R.CPIO_START]:
        raise R.RepackError("verification failed: kernel prefix changed")
    if new_payload_bytes[R.SIZE_OFF + R.SIZE_FIELD_LEN:] != base_payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:]:
        raise R.RepackError("verification failed: post-initramfs bytes changed")
    if struct.unpack_from("<Q", new_payload_bytes, R.SIZE_OFF)[0] != new_size:
        raise R.RepackError("verification failed: __initramfs_size not updated")
    out_entries = R.parse_cpio(new_payload_bytes)
    if out_entries[-1].raw != base_entries[-1].raw:
        raise R.RepackError("verification failed: cpio trailer changed")
    if any(new_payload_bytes[out_entries[-1].raw_end:R.SIZE_OFF]):
        raise R.RepackError("verification failed: nonzero cpio padding/gap")
    if R.CPIO_START + new_size > R.SIZE_OFF:
        raise R.RepackError("verification failed: archive overruns SIZE_OFF")

    kept = [e for e in real if e.index not in removed_idx]
    expected_names = [e.name for e in kept] + [n for n, _, _, _ in new_entries]
    got_real = [e for e in out_entries if e.name != R.TRAILER]
    if [e.name for e in got_real] != expected_names:
        raise R.RepackError("verification failed: entry ordering/name mismatch")
    base_by_name = {e.name: e for e in real}
    for e in got_real:
        if e.name in base_by_name:
            if e.raw != base_by_name[e.name].raw:
                raise R.RepackError(f"verification failed: kept entry {e.name!r} changed")
        else:
            src = next(x for x in new_entries if x[0] == e.name)
            if e.raw != src[2]:
                raise R.RepackError(f"verification failed: added entry {e.name!r} record mismatch")
            if R.sha256_bytes(new_payload_bytes[e.data_start:e.data_end]) != src[3]:
                raise R.RepackError(f"verification failed: added entry {e.name!r} data sha mismatch")
            if e.size != len(src[1]):
                raise R.RepackError(f"verification failed: added entry {e.name!r} size mismatch")

    print("== p154_build.py verification ==")
    print("ELF prefix OK")
    print("kernel prefix OK")
    print("cpio entries OK")
    print("post-initramfs bytes OK")
    print("no shadowed/duplicate names OK")
    print("OK")

    if args.dry_run:
        print("DRY RUN: no files written")
        print(f"new archive: entries={len(out_entries)} raw={len(new_archive)} padded={new_size} "
              f"capacity={R.CAPACITY} slack={R.CAPACITY - new_size}")
        return 0

    # Write p154 in workspace and tftproot; copy p152 dtb as p154 dtb (both).
    dtb = BASE_DTB.read_bytes()
    if R.sha256_bytes(dtb) != EXPECT_SHA[BASE_DTB]:
        raise R.RepackError("dtb changed mid-build")
    for target in (OUT_ELF, TFTP / OUT_ELF.name):
        atomic_write(target, out_data)
        if R.sha256_file(target) != R.sha256_bytes(out_data):
            raise R.RepackError(f"readback sha mismatch for {target}")
    for target in (OUT_DTB, TFTP / OUT_DTB.name):
        atomic_write(target, dtb)
        if R.sha256_file(target) != R.sha256_bytes(dtb):
            raise R.RepackError(f"dtb readback sha mismatch for {target}")

    # Re-read the written ELF and re-validate end-to-end.
    rp, rpl = R.load_payload(OUT_ELF)
    re_entries, re_raw_end, re_raw_size, re_stored = R.inspect_archive(rpl, str(OUT_ELF))
    if rp != base_prefix or re_stored != new_size or re_raw_size != len(new_archive):
        raise R.RepackError("post-write verification failed")
    if rpl[R.SIZE_OFF + R.SIZE_FIELD_LEN:] != base_payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:]:
        raise R.RepackError("post-write post-initramfs region mismatch")
    re_real = [e for e in re_entries if e.name != R.TRAILER]

    print(f"base: {BASE}")
    print(f"base sha256: {R.sha256_file(BASE)}")
    print(f"base archive: entries={len(base_entries)} raw={base_raw_size} padded={base_stored} slack={R.CAPACITY - base_stored}")
    print("removed:")
    for e in sorted(removed, key=lambda x: x.index):
        print(f"  - {e.name} size={e.size} sha256={R.sha256_bytes(base_payload[e.data_start:e.data_end])} ino={e.fields[0]}")
    print("added:")
    for e in re_real:
        if e.name in {n for n, _, _, _ in new_entries}:
            d = rpl[e.data_start:e.data_end]
            print(f"  + {e.name} size={e.size} sha256={R.sha256_bytes(d)} mode={oct(e.fields[1])} ino={e.fields[0]} mtime={e.fields[5]}")
    print(f"new archive: entries={len(re_entries)} raw={re_raw_size} padded={re_stored} "
          f"capacity={R.CAPACITY} slack={R.CAPACITY - re_stored}")
    print(f"__initramfs_size: {base_stored} -> {re_stored} (offset {R.SIZE_OFF})")
    print(f"output: {OUT_ELF} size={OUT_ELF.stat().st_size} sha256={R.sha256_file(OUT_ELF)}")
    print(f"tftp:   {TFTP / OUT_ELF.name} size={(TFTP / OUT_ELF.name).stat().st_size} sha256={R.sha256_file(TFTP / OUT_ELF.name)}")
    print(f"dtb:    {OUT_DTB} sha256={R.sha256_file(OUT_DTB)}; {TFTP / OUT_DTB.name} sha256={R.sha256_file(TFTP / OUT_DTB.name)}")
    print(f"base unchanged: {R.sha256_file(BASE) == EXPECT_SHA[BASE]}")
    print("post-write verification: ELF prefix OK; cpio entries OK; post-initramfs bytes OK")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except R.RepackError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)
