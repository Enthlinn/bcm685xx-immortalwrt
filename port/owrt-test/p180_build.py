#!/usr/bin/env python3
"""Build k618p180.elf (M8 E4 coexistence stress image) from k618p171.elf.

Goal: keep the full WiFi production userland (hostapd/wpa_supplicant/hostapd_cli
under /opt/wifi/native, libcrypto/libssl, start-wifi.sh, hostapd confs, firmware
in etc/wlan) and SSH (dropbear) while adding dhd.ko + gbpmdiag.ko next to the
p171 xrdp_m3_probe.ko (PH3 + ND1 Stage B netdev/ARL/PHY full module).

Base: port/owrt-test/k618p171.elf (sha256 2f9aff8e...3dbf), dtb k618p171.dtb
      (sha256 621fdcc9...cf15, identical to p152/p154 dtb).
Remove: lib/modules/6.18.69/rdpa_core_probe.ko (4,466,984 B, raw record
      4,467,136 B). Rationale (see docs/plans/M8-e4-image.md):
      - not listed in etc/modules.d/40-bcm6858-drivers (only bcm_support_probe
        + bdmf_probe are auto-loaded in this base);
      - its own modinfo depends=rdpa_gpl_probe,bdmf_probe,bcm_support_probe,
        bcm_lport_phys and rdpa_gpl_probe.ko is absent from this base archive,
        so it cannot be loaded here anyway;
      - xrdp_m3_probe depends bcm_lport_phys,bcm_support_probe,bdmf_probe;
        dhd/gbpmdiag depend bcm_support_probe; none depend on rdpa_core_probe;
      - only reference left in rootfs text is apk package metadata
        (lib/apk/db/installed, lib/apk/packages/kmod-bcm6858-drivers.list);
      - E1 (p154, same base minus 6 files) empirically ran xrdp + dhd with only
        bcm_support_probe + bdmf_probe loaded, no rdpa_core_probe.
Add: lib/modules/6.18.69/dhd.ko (6,357,776 B sha256 d77e25da...f7e8)
     lib/modules/6.18.69/gbpmdiag.ko (44,640 B sha256 590f1104...dd3dc)

Read-only import of repack_m3.py helpers; atomic writes; refuses to overwrite
an existing p180 artifact; does NOT write /mnt/c/tftproot.
"""
from __future__ import annotations

import argparse
import os
import struct
import sys
import tempfile
from pathlib import Path

WORKSPACE = Path("/home/enthlinn/BGW320")
HERE = WORKSPACE / "port/owrt-test"
sys.path.insert(0, str(HERE))
import repack_m3 as R  # noqa: E402  (read-only helper import)

BASE = HERE / "k618p171.elf"
BASE_DTB = HERE / "k618p171.dtb"
OUT_ELF = HERE / "k618p180.elf"
OUT_DTB = HERE / "k618p180.dtb"

REMOVE = [
    "lib/modules/6.18.69/rdpa_core_probe.ko",
]

ADD = [
    ("lib/modules/6.18.69/dhd.ko", WORKSPACE / "immortalwrt/files/lib/modules/6.18.69/dhd.ko",
     WORKSPACE / "immortalwrt/build_dir/target-aarch64_cortex-a53_musl/root-bcm6858/lib/modules/6.18.69/dhd.ko"),
    ("lib/modules/6.18.69/gbpmdiag.ko", WORKSPACE / "immortalwrt/files/lib/modules/6.18.69/gbpmdiag.ko",
     WORKSPACE / "immortalwrt/build_dir/target-aarch64_cortex-a53_musl/root-bcm6858/lib/modules/6.18.69/gbpmdiag.ko"),
]

# Match working p65 / p154 / xrdp module conventions (mode 0664, fixed mtime).
MODULE_MTIME = 1797328469
MODULE_MODE = 0o100664

EXPECT_SHA = {
    BASE: "2f9aff8e887f5b9cbbe97e3fe72d0add19e04cead82ecf44c45ea9de5a8e3dbf",
    BASE_DTB: "621fdcc94c82684f4c4a5bf59a97e72b30a73cd6d732ca8e8219a3e54f63cf15",
    ADD[0][1]: "d77e25da021e0cb6df14330953082297db88a59e0c867e15d2c34357a235f7e8",
    ADD[0][2]: "d77e25da021e0cb6df14330953082297db88a59e0c867e15d2c34357a235f7e8",
    ADD[1][1]: "590f1104c5cbc71f0c442e2aa495fc9fddab28c8ca7370b6d59a6b65d42dd3dc",
    ADD[1][2]: "590f1104c5cbc71f0c442e2aa495fc9fddab28c8ca7370b6d59a6b65d42dd3dc",
}

# Removed entry sha256 in the base (checked before removal).
EXPECT_REMOVE_SHA = {
    "lib/modules/6.18.69/rdpa_core_probe.ko":
        "375bbed7267e0a8bb788b1ede7e721cb8545f013c84bee864ecb89765bd2722d",
}

# Must be preserved byte-identically (sha256, optional size) in the output.
KEEP_EMBEDDED = {
    "lib/modules/6.18.69/xrdp_m3_probe.ko":
        ("85d7eacad80cac6bb401f7b53fb4fe14105d336e2b82e43587f5b209d99ff255", 1636240),
    "lib/modules/6.18.69/bcm_support_probe.ko":
        ("95132b2831434a2eea4e66cbce225a5f6f245add241c8398e5da630541ef7c97", 146504),
    "lib/modules/6.18.69/bdmf_probe.ko":
        ("4c64f9b2d34c8f766c86297eac7b41fe9e4a24a52ba43f197e1ec19c47929a32", 340160),
    "lib/modules/6.18.69/bcm_lport_phys.ko":
        ("b72567272c57557ef061247701a68541df8facea26267e04e7f80834fa060a0c", 1703504),
    "usr/sbin/dropbear":
        ("c76454fbdde008c6215e9ee59d953d00c85d1ca8d6a053bc8373856dd7b77729", 238787),
    "usr/lib/libcrypto.so.3":
        ("e35cb34b5a3adb82fb84d1a70ebd1cc52b9347cedb58869d762e806ff2b3d5e2", 4969440),
    "usr/lib/libssl.so.3":
        ("83de8499660b6a704eac4b51436fa5fccbf4425753318aee9167dc002308e4b2", 1095460),
    "opt/wifi/native/bin/hostapd":
        ("7c8c24bd7556be870bf1be80797ca115d6dcb7df22c2f44a5915c97bc0b6c6c3", 514281),
    "opt/wifi/native/bin/hostapd_cli":
        ("eec2454ccc666fddafb997a359cd9b44139838c65a627a87f77a9c6a435800b3", 45155),
    "opt/wifi/native/bin/wpa_supplicant":
        ("0dc223d555de96a03a08810004e8c873a09781d3f7d09d8b4562506ad314c9b8", 473337),
    "usr/sbin/start-wifi.sh":
        ("6ff56e40898aed61574c8104f8ea32aa0fb89a0de0ebeaf4da194b543e422858", 14541),
    "usr/sbin/hostapd":
        ("722c2b47371e6dd08b27971d8b78a5fc4f35f76579d83935db57f358dc59d6e7", 314),
    "usr/sbin/hostapd_cli":
        ("70e4c08e3c196c04aa933081a736ab97370e1b03c5b47303063042795131b707", 322),
    "etc/wifi/hostapd-2g.conf":
        ("a62f50c1ef958711310c1607bddda63a0b0873f1b66535e44da03b63478aed51", 303),
    "etc/wifi/hostapd-5g.conf":
        ("5d9a262d53b3c37199236a362fdbac4f32a0a382712a97c7dbd382303ea0a24d", 250),
    "etc/wifi/hostapd-5g-wpa2.conf":
        ("a50553e8e0b3620c5c884cc8fd91486b9d83e9cb79ff038ec4644084944b6e0d", 312),
    "etc/wifi/hostapd-wpa2.conf":
        ("4b5ae869935afcdbd7ada19d23b50de30fbf19ffcfac7fa856070be36a578433", 309),
    "etc/wifi/wpa_supplicant.conf":
        ("0fc1075fc2dfbae3fa8a61e3fbf242c42259b969d59a8cf3bb80cf8dcccc6d1a", 258),
    "etc/wlan/dhd/43684b0/rtecdc.bin":
        ("b7ec4e83f5c84c398283bc306abd7f15220d37d5bd8ac868b958951ad1c4059b", 1957473),
    "etc/wlan/dhd/43684b0/nvram.txt":
        ("1094e7d3c0c2744dced4ff5bf75558c4656b11048bc672b50cfec754e06101d5", 20799),
    "etc/wlan/dhd/43684b0/nvram-unit0.txt":
        ("9ab032ff621140ff12b367d0d7970422ce9ca2f1d1b41003e8666d61a07e4a4f", 7414),
    "etc/wlan/dhd/43684b0/nvram-unit1.txt":
        ("aca320ca7585ca10aca2dc1a792f9d6c48ee4a0c8a2c27f288919e8fd746c3ff", 7389),
    "etc/wlan/dhd/43684b0/nvram-unit2.txt":
        ("952c40c410a9d001adc11807f88ff412ab1340ce45335192e89a2b3338899060", 4366),
    "etc/modules.d/40-bcm6858-drivers":
        ("b0a6239f7855289bb5fc77b85b857aeabfac62653695d21c86164044e858345f", 29),
    "opt/wifi/native/lib/libnl-tiny.so":
        ("bad5c0328298995d962322d041b2fe709dc90177d531347bb68fc7b1dc19c68e", 41530),
    "opt/wifi/native/lib/libubox.so.20210516":
        ("19d2b71511f1c065efe4baf3489d6214dbe2d84a89a53113f2794e9a41496600", 53329),
    "opt/wifi/native/lib/libubus.so.20210630":
        ("f40271d3f1e51361b117ece2a35f6ff1a159d15d434762df3ef40229f1116595", 24714),
}

# Sanity constants for the p171 base layout.
BASE_STORED = 26715136
BASE_ENTRIES = 795
BASE_REAL = 794


def atomic_write(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp = tempfile.mkstemp(prefix=path.name + ".", suffix=".tmp", dir=str(path.parent))
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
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

    # TAG protection: refuse if any p180 output already exists.
    existing = [p for p in [OUT_ELF, OUT_DTB] if p.exists()]
    if existing:
        print("REFUSING: p180 output already exists: " + ", ".join(str(p) for p in existing), file=sys.stderr)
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
    if len(base_entries) != BASE_ENTRIES or len(real) != BASE_REAL or base_stored != BASE_STORED:
        print(f"REFUSING: unexpected p171 base layout entries={len(base_entries)} real={len(real)} stored={base_stored}",
              file=sys.stderr)
        return 2

    # Resolve removals: each must exist exactly once.
    removed = []
    for name in REMOVE:
        hits = [e for e in real if e.name == name]
        if len(hits) != 1:
            print(f"REFUSING: expected exactly 1 entry {name!r}, found {len(hits)}", file=sys.stderr)
            return 2
        e = hits[0]
        got_sha = R.sha256_bytes(base_payload[e.data_start:e.data_end])
        want_sha = EXPECT_REMOVE_SHA.get(name)
        if want_sha and got_sha != want_sha:
            print(f"REFUSING: removed entry {name!r} sha mismatch got {got_sha} want {want_sha}", file=sys.stderr)
            return 2
        removed.append(e)
    removed_idx = {e.index for e in removed}
    if any(e.name in {n for n, _, _ in ADD} for e in real):
        print("REFUSING: one of the added module entries already exists in base", file=sys.stderr)
        return 2

    # Verify key retained entries exist in base before/after (hashes checked below).
    base_by_name = {e.name: e for e in real}
    for name, (want_sha, want_size) in KEEP_EMBEDDED.items():
        e = base_by_name.get(name)
        if e is None:
            print(f"REFUSING: required retained entry missing in base: {name}", file=sys.stderr)
            return 2
        if want_size is not None and e.size != want_size:
            print(f"REFUSING: retained entry {name} size {e.size} != {want_size}", file=sys.stderr)
            return 2
        if want_sha is not None:
            got = R.sha256_bytes(base_payload[e.data_start:e.data_end])
            if got != want_sha:
                print(f"REFUSING: retained entry {name} sha {got} != {want_sha}", file=sys.stderr)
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

    # ---- verification (same guarantees as p154_build.py / repack_m3.py) ----
    if out_data[:R.ELF_OFF] != base_prefix:
        raise R.RepackError("verification failed: ELF header/prefix changed")
    if new_payload_bytes[:R.CPIO_START] != base_payload[:R.CPIO_START]:
        raise R.RepackError("verification failed: kernel prefix changed")
    if new_payload_bytes[R.SIZE_OFF + R.SIZE_FIELD_LEN:] != base_payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:]:
        raise R.RepackError("verification failed: post-initramfs bytes changed")
    if struct.unpack_from("<Q", new_payload_bytes, R.SIZE_OFF)[0] != new_size:
        raise R.RepackError("verification failed: __initramfs_size not updated")
    if len(out_data) != len(base_prefix) + len(base_payload):
        raise R.RepackError("verification failed: ELF total size changed")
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
    if len(got_real) != len(set(e.name for e in got_real)):
        raise R.RepackError("verification failed: duplicate names in output")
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
    out_by_name = {e.name: e for e in got_real}
    for name in REMOVE:
        if name in out_by_name:
            raise R.RepackError(f"verification failed: removed entry {name!r} still present")
    # Retained WiFi/SSH/xrdp/dep entries must be identical records in output.
    for name in KEEP_EMBEDDED:
        if name not in out_by_name:
            raise R.RepackError(f"verification failed: required entry {name!r} missing in output")
        if out_by_name[name].raw != base_by_name[name].raw:
            raise R.RepackError(f"verification failed: required entry {name!r} record changed")

    print("== p180_build.py verification ==")
    print("ELF prefix OK")
    print("kernel prefix OK")
    print("cpio entries OK")
    print("post-initramfs bytes OK")
    print("retained WiFi/SSH/xrdp/dependency entries OK")
    print("no shadowed/duplicate names OK")
    print("OK")

    if args.dry_run:
        print("DRY RUN: no files written")
        print(f"new archive: entries={len(out_entries)} real={len(got_real)} raw={len(new_archive)} "
              f"padded={new_size} capacity={R.CAPACITY} slack={R.CAPACITY - new_size}")
        return 0

    dtb = BASE_DTB.read_bytes()
    if R.sha256_bytes(dtb) != EXPECT_SHA[BASE_DTB]:
        raise R.RepackError("dtb changed mid-build")
    atomic_write(OUT_ELF, out_data)
    if R.sha256_file(OUT_ELF) != R.sha256_bytes(out_data):
        raise R.RepackError(f"readback sha mismatch for {OUT_ELF}")
    atomic_write(OUT_DTB, dtb)
    if R.sha256_file(OUT_DTB) != R.sha256_bytes(dtb):
        raise R.RepackError(f"dtb readback sha mismatch for {OUT_DTB}")

    # Re-read the written ELF and re-validate end-to-end.
    rp, rpl = R.load_payload(OUT_ELF)
    re_entries, re_raw_end, re_raw_size, re_stored = R.inspect_archive(rpl, str(OUT_ELF))
    if rp != base_prefix or re_stored != new_size or re_raw_size != len(new_archive):
        raise R.RepackError("post-write verification failed")
    if rpl[R.SIZE_OFF + R.SIZE_FIELD_LEN:] != base_payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:]:
        raise R.RepackError("post-write post-initramfs region mismatch")
    re_real = [e for e in re_entries if e.name != R.TRAILER]
    re_by_name = {e.name: e for e in re_real}
    for name, (want_sha, want_size) in KEEP_EMBEDDED.items():
        e = re_by_name[name]
        if want_size is not None and e.size != want_size:
            raise R.RepackError(f"post-write size mismatch for retained {name}")
        if want_sha is not None and R.sha256_bytes(rpl[e.data_start:e.data_end]) != want_sha:
            raise R.RepackError(f"post-write sha mismatch for retained {name}")

    print(f"base: {BASE}")
    print(f"base sha256: {R.sha256_file(BASE)}")
    print(f"base archive: entries={len(base_entries)} real={len(real)} raw={base_raw_size} "
          f"padded={base_stored} slack={R.CAPACITY - base_stored}")
    print("removed:")
    for e in sorted(removed, key=lambda x: x.index):
        print(f"  - {e.name} size={e.size} sha256={R.sha256_bytes(base_payload[e.data_start:e.data_end])} "
              f"ino={e.fields[0]} reason=unused rdpa core (not in modules.d; rdpa_gpl_probe absent; no xrdp/dhd dep)")
    print("added:")
    for e in re_real:
        if e.name in {n for n, _, _, _ in new_entries}:
            d = rpl[e.data_start:e.data_end]
            print(f"  + {e.name} size={e.size} sha256={R.sha256_bytes(d)} mode={oct(e.fields[1])} "
                  f"ino={e.fields[0]} mtime={e.fields[5]}")
    print("retained (key):")
    for name in ("lib/modules/6.18.69/xrdp_m3_probe.ko", "usr/sbin/dropbear", "usr/lib/libcrypto.so.3",
                 "usr/lib/libssl.so.3", "opt/wifi/native/bin/hostapd", "opt/wifi/native/bin/wpa_supplicant",
                 "opt/wifi/native/bin/hostapd_cli", "usr/sbin/start-wifi.sh", "etc/wlan/dhd/43684b0/rtecdc.bin"):
        e = re_by_name[name]
        print(f"  = {name} size={e.size} sha256={R.sha256_bytes(rpl[e.data_start:e.data_end])}")
    print(f"new archive: entries={len(re_entries)} real={len(re_real)} raw={re_raw_size} padded={re_stored} "
          f"capacity={R.CAPACITY} slack={R.CAPACITY - re_stored}")
    print(f"__initramfs_size: {base_stored} -> {re_stored} (offset {R.SIZE_OFF})")
    print(f"output: {OUT_ELF} size={OUT_ELF.stat().st_size} sha256={R.sha256_file(OUT_ELF)}")
    print(f"dtb:    {OUT_DTB} size={OUT_DTB.stat().st_size} sha256={R.sha256_file(OUT_DTB)}")
    e = re_by_name["lib/modules/6.18.69/xrdp_m3_probe.ko"]
    print(f"embedded xrdp_m3_probe.ko: size={e.size} "
          f"sha256={R.sha256_bytes(rpl[e.data_start:e.data_end])} (p171-build record 85d7eaca...ff255)")
    print(f"base unchanged: {R.sha256_file(BASE) == EXPECT_SHA[BASE]}")
    print("post-write verification: ELF prefix OK; cpio entries OK; post-initramfs bytes OK; "
          "retained entries OK; embedded ko sha OK")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except R.RepackError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)
