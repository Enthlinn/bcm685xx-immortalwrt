#!/usr/bin/env python3
"""p187_build.py -- BGW320-505 M8 P3 (m8l1w4) image builder.

Base: k618p186.elf (P2: xrdp_m3_probe with port4 XFI/TX/RX support + WiFi userland).
Only the initramfs cpio archive is rebuilt; every unchanged entry keeps its
original raw newc bytes.

Overlay (port/owrt-test/p187_overlay/):
  + etc/modules.d/60-xrdp-m3            (autoload bcm_lport_phys + xrdp_m3_probe P2 params)
  ~ etc/board.d/02_network              (br-lan = m3lan1 m3lan4, 192.168.1.77/24)
  + etc/uci-defaults/99-xrdp-m3-br-mac  (pin br-lan MAC to port1 7d:3c)

DTB: unchanged vs p182/p186 (k618p187.dtb is a byte copy of k618p186.dtb).
"""
import argparse
import hashlib
import os
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import repack_m3 as R  # noqa: E402

BASE = HERE / "k618p186.elf"
BASE_SHA = "900d7baaa0a613814c8460784d57ed84c215e1e8f958c7a538a661105b723a06"
BASE_ENTRIES = 799
BASE_REAL = 798
BASE_STORED = 28686336

BASE_DTB = HERE / "k618p186.dtb"
DTB_SHA = "910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5"
DTB_SIZE = 7661

OUT_ELF = HERE / "k618p187.elf"
OUT_DTB = HERE / "k618p187.dtb"

OVERLAY = HERE / "p187_overlay"
MODULES_D_DHD = "etc/modules.d/50-dhd"

# Overlay entries: name -> (mode, template entry name in base)
ADDED = {
    "etc/modules.d/60-xrdp-m3": (0o100644, MODULES_D_DHD),
    "etc/uci-defaults/99-xrdp-m3-br-mac": (0o100755, "etc/uci-defaults/10_migrate-shadow"),
}
REPLACED = {
    "etc/board.d/02_network": (None, "etc/board.d/02_network"),  # keep base mode
}

KEY_RETAIN = [
    "etc/rc.local",
    "etc/modules.d/50-dhd",
    "etc/modules.d/40-bcm6858-drivers",
    "usr/sbin/start-wifi.sh",
    "usr/sbin/dropbear",
    "lib/modules/6.18.69/xrdp_m3_probe.ko",
    "lib/modules/6.18.69/bcm_lport_phys.ko",
    "lib/modules/6.18.69/dhd.ko",
    "etc/config/firewall",
    "etc/config/dhcp",
    "etc/init.d/boot",
    "lib/functions/uci-defaults.sh",
    "etc/board.d/99-default_network",
    "bin/board_detect",
    "bin/config_generate",
]


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def atomic_write(path: Path, data: bytes, mode: int = 0o644) -> None:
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


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()

    existing = [p for p in (OUT_ELF, OUT_DTB) if p.exists()]
    if existing:
        print("REFUSING: p187 output already exists: " + ", ".join(str(p) for p in existing), file=sys.stderr)
        return 2

    if not BASE.is_file() or R.sha256_file(BASE) != BASE_SHA:
        print(f"REFUSING: base {BASE} missing or sha != {BASE_SHA}", file=sys.stderr)
        return 2
    if not BASE_DTB.is_file() or R.sha256_file(BASE_DTB) != DTB_SHA or BASE_DTB.stat().st_size != DTB_SIZE:
        print(f"REFUSING: base DTB {BASE_DTB} mismatch", file=sys.stderr)
        return 2

    base_prefix, base_payload = R.load_payload(BASE)
    base_entries, base_raw_end, base_raw_size, base_stored = R.inspect_archive(base_payload, str(BASE))
    real = [e for e in base_entries if e.name != R.TRAILER]
    if len(base_entries) != BASE_ENTRIES or len(real) != BASE_REAL or base_stored != BASE_STORED:
        print(f"REFUSING: unexpected p186 base layout entries={len(base_entries)} real={len(real)} "
              f"stored={base_stored}", file=sys.stderr)
        return 2
    base_by_name = {}
    for e in real:
        if e.name in base_by_name:
            print(f"REFUSING: duplicate base entry {e.name!r}", file=sys.stderr)
            return 2
        base_by_name[e.name] = e

    for name in KEY_RETAIN + list(REPLACED) + [t for _, t in ADDED.values()]:
        if name not in base_by_name:
            print(f"REFUSING: required base entry missing: {name}", file=sys.stderr)
            return 2
    for name in ADDED:
        if name in base_by_name:
            print(f"REFUSING: planned new entry already exists in base: {name}", file=sys.stderr)
            return 2

    # Base invariants documented by P2.
    fw = base_payload[base_by_name["etc/config/firewall"].data_start:base_by_name["etc/config/firewall"].data_end].decode()
    if "list   network\t\t'lan'" not in fw and "list network 'lan'" not in fw:
        print("REFUSING: base firewall has no lan zone on network 'lan'", file=sys.stderr)
        return 2
    rc = base_payload[base_by_name["etc/rc.local"].data_start:base_by_name["etc/rc.local"].data_end].decode()
    if "wifi-autostart" not in rc:
        print("REFUSING: base rc.local lacks wifi-autostart hook", file=sys.stderr)
        return 2
    dhdr = base_payload[base_by_name[MODULES_D_DHD].data_start:base_by_name[MODULES_D_DHD].data_end].decode()
    if "xrdp_m3_probe" in dhdr:
        print("REFUSING: base 50-dhd unexpectedly references xrdp_m3_probe", file=sys.stderr)
        return 2

    # Load overlay files.
    overlay_data: dict[str, bytes] = {}
    for name in [*ADDED, *REPLACED]:
        f = OVERLAY / name
        if not f.is_file():
            print(f"REFUSING: overlay file missing: {f}", file=sys.stderr)
            return 2
        overlay_data[name] = f.read_bytes()

    # Sanity checks on overlay content.
    mods = overlay_data["etc/modules.d/60-xrdp-m3"].decode()
    if "xrdp_m3_probe" not in mods or "lport_ports=0x12" not in mods or "diag=0" not in mods:
        print("REFUSING: 60-xrdp-m3 overlay content unexpected", file=sys.stderr)
        return 2
    if "m3lan1 m3lan4" not in overlay_data["etc/board.d/02_network"].decode():
        print("REFUSING: 02_network overlay missing bridge ports", file=sys.stderr)
        return 2
    if "20:78:52:c9:7d:3c" not in overlay_data["etc/uci-defaults/99-xrdp-m3-br-mac"].decode():
        print("REFUSING: br-mac uci-default missing MAC", file=sys.stderr)
        return 2

    max_ino = max(e.fields[0] for e in real)
    next_ino = max_ino + 1
    now_mtime = int(os.stat(OVERLAY).st_mtime)

    replaced: dict[str, tuple[bytes, int, bytes]] = {}
    for name, (mode, tpl) in REPLACED.items():
        e = base_by_name[name]
        fields = list(e.fields)
        fields[0] = next_ino
        next_ino += 1
        fields[1] = e.fields[1] if mode is None else mode
        fields[5] = now_mtime
        raw = R.build_entry(name, overlay_data[name], template_fields=fields)
        replaced[name] = (raw, fields[0], overlay_data[name])

    added: dict[str, tuple[bytes, int, bytes]] = {}
    for name, (mode, tpl) in ADDED.items():
        t = base_by_name[tpl]
        fields = list(t.fields)
        fields[0] = next_ino
        next_ino += 1
        fields[1] = mode
        fields[2] = 0
        fields[3] = 0
        fields[5] = now_mtime
        raw = R.build_entry(name, overlay_data[name], template_fields=fields)
        added[name] = (raw, fields[0], overlay_data[name])

    parts: list[bytes] = []
    for e in base_entries:
        if e.name == R.TRAILER:
            continue
        if e.name in replaced:
            parts.append(replaced[e.name][0])
        else:
            parts.append(e.raw)
    for raw, _, _ in added.values():
        parts.append(raw)
    parts.append(base_entries[-1].raw)
    new_archive = b"".join(parts)
    new_size = R.align512(len(new_archive))
    if new_size > R.CAPACITY:
        print(f"REFUSING: new padded size {new_size} exceeds capacity {R.CAPACITY}", file=sys.stderr)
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
    new_payload += (new_size).to_bytes(R.SIZE_FIELD_LEN, "little")
    new_payload += base_payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:]
    if len(new_payload) != len(base_payload):
        raise R.RepackError(f"payload length changed {len(base_payload)} -> {len(new_payload)}")
    new_payload_bytes = bytes(new_payload)
    out_data = base_prefix + new_payload_bytes

    # In-memory verification before writing.
    got_entries, got_raw_end, got_raw_size, got_stored = R.inspect_archive(new_payload_bytes, "p187-in-memory")
    got_real = [e for e in got_entries if e.name != R.TRAILER]
    want_added = len(ADDED)  # replaced keeps count
    if len(got_entries) != BASE_ENTRIES + want_added or len(got_real) != BASE_REAL + want_added:
        raise R.RepackError(f"verification failed: entry count {len(got_entries)}/{len(got_real)}")
    if got_stored != new_size or got_raw_size != len(new_archive):
        raise R.RepackError("verification failed: size field/raw size mismatch")
    got_by_name = {}
    for e in got_real:
        if e.name in got_by_name:
            raise R.RepackError(f"verification failed: duplicate output entry {e.name!r}")
        got_by_name[e.name] = e
    for e in real:
        if e.name in replaced:
            continue
        de = got_by_name.get(e.name)
        if de is None:
            raise R.RepackError(f"verification failed: missing retained entry {e.name!r}")
        if de.raw != e.raw or de.fields != e.fields:
            raise R.RepackError(f"verification failed: retained entry {e.name!r} changed")
    for name, (raw, ino, data) in {**replaced, **added}.items():
        e = got_by_name[name]
        if e.raw != raw:
            raise R.RepackError(f"verification failed: new record mismatch for {name!r}")
        if sha256_bytes(new_payload_bytes[e.data_start:e.data_end]) != sha256_bytes(data):
            raise R.RepackError(f"verification failed: data sha mismatch for {name!r}")
        if e.size != len(data):
            raise R.RepackError(f"verification failed: data size mismatch for {name!r}")
    for name in KEY_RETAIN:
        if got_by_name[name].raw != base_by_name[name].raw:
            raise R.RepackError(f"verification failed: key retained entry changed: {name}")
    if new_payload_bytes[R.SIZE_OFF + R.SIZE_FIELD_LEN:] != base_payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:]:
        raise R.RepackError("verification failed: post-initramfs bytes changed")
    if new_payload_bytes[:R.CPIO_START] != base_payload[:R.CPIO_START]:
        raise R.RepackError("verification failed: pre-cpio payload changed")
    if new_payload_bytes[R.CPIO_START + new_size:R.SIZE_OFF] != b"\x00" * gap_len:
        raise R.RepackError("verification failed: gap not zero")
    if new_payload_bytes[R.CPIO_START + len(new_archive):R.CPIO_START + new_size] != b"\x00" * (new_size - len(new_archive)):
        raise R.RepackError("verification failed: padding not zero")
    if out_data[:4] != b"\x7fELF" or out_data[:R.ELF_OFF] != base_prefix:
        raise R.RepackError("verification failed: ELF prefix changed")

    print("== p187_build.py verification (in-memory) ==")
    print("ELF prefix OK")
    print("kernel prefix OK")
    print("cpio entries OK")
    print("post-initramfs bytes OK")
    print("all unchanged entries raw-identical OK")
    print("retained entries (xrdp ko / bcm_lport_phys / dhd / firewall / rc.local) OK")
    print("no duplicate names OK")
    print("OK")

    if args.dry_run:
        print("DRY RUN: no files written")
        print(f"new archive: entries={len(got_entries)} real={len(got_real)} raw={len(new_archive)} "
              f"padded={new_size} capacity={R.CAPACITY} slack={R.CAPACITY - new_size}")
        return 0

    dtb = BASE_DTB.read_bytes()
    atomic_write(OUT_ELF, out_data)
    if R.sha256_file(OUT_ELF) != sha256_bytes(out_data):
        raise R.RepackError(f"readback sha mismatch for {OUT_ELF}")
    atomic_write(OUT_DTB, dtb)
    if R.sha256_file(OUT_DTB) != sha256_bytes(dtb):
        raise R.RepackError(f"dtb readback sha mismatch for {OUT_DTB}")

    # Re-read written ELF and re-validate end-to-end.
    rp, rpl = R.load_payload(OUT_ELF)
    re_entries, re_raw_end, re_raw_size, re_stored = R.inspect_archive(rpl, str(OUT_ELF))
    if rp != base_prefix or re_stored != new_size or re_raw_size != len(new_archive):
        raise R.RepackError("post-write verification failed: prefix/size")
    if len(re_entries) != BASE_ENTRIES + want_added:
        raise R.RepackError("post-write verification failed: entry count")
    re_real = [e for e in re_entries if e.name != R.TRAILER]
    re_by_name = {e.name: e for e in re_real}
    for e in real:
        if e.name in replaced:
            continue
        if re_by_name[e.name].raw != e.raw:
            raise R.RepackError(f"post-write verification failed: retained entry changed {e.name!r}")
    for name, (raw, ino, data) in {**replaced, **added}.items():
        e = re_by_name[name]
        if e.raw != raw or e.size != len(data) or sha256_bytes(rpl[e.data_start:e.data_end]) != sha256_bytes(data):
            raise R.RepackError(f"post-write verification failed for {name!r}")
    for name in KEY_RETAIN:
        if re_by_name[name].raw != base_by_name[name].raw:
            raise R.RepackError(f"post-write verification failed: retained {name!r} changed")
    if rpl[R.SIZE_OFF + R.SIZE_FIELD_LEN:] != base_payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:]:
        raise R.RepackError("post-write verification failed: post-initramfs region mismatch")
    if R.sha256_file(BASE) != BASE_SHA:
        raise R.RepackError("base image changed during build")

    print(f"base: {BASE}")
    print(f"base sha256: {BASE_SHA}")
    print(f"base archive: entries={len(base_entries)} real={len(real)} raw={base_raw_size} "
          f"padded={base_stored} slack={R.CAPACITY - base_stored}")
    print("removed: none")
    print("replaced:")
    for name in REPLACED:
        e = re_by_name[name]
        print(f"  ~ {name} size {base_by_name[name].size} -> {e.size} mode={oct(e.fields[1])} ino={e.fields[0]} "
              f"sha256={sha256_bytes(rpl[e.data_start:e.data_end])}")
    print("added:")
    for name in ADDED:
        e = re_by_name[name]
        print(f"  + {name} size={e.size} mode={oct(e.fields[1])} ino={e.fields[0]} mtime={e.fields[5]} "
              f"sha256={sha256_bytes(rpl[e.data_start:e.data_end])}")
    print("retained (key):")
    for name in KEY_RETAIN:
        e = re_by_name[name]
        print(f"  = {name} size={e.size} sha256={sha256_bytes(rpl[e.data_start:e.data_end])}")
    print(f"new archive: entries={len(re_entries)} real={len(re_real)} raw={re_raw_size} padded={re_stored} "
          f"capacity={R.CAPACITY} slack={R.CAPACITY - re_stored}")
    print(f"__initramfs_size: {base_stored} -> {re_stored} (offset {R.SIZE_OFF})")
    print(f"output: {OUT_ELF} size={OUT_ELF.stat().st_size} sha256={R.sha256_file(OUT_ELF)} "
          f"md5={hashlib.md5(OUT_ELF.read_bytes()).hexdigest()}")
    print(f"dtb:    {OUT_DTB} size={OUT_DTB.stat().st_size} sha256={R.sha256_file(OUT_DTB)} "
          f"md5={hashlib.md5(dtb).hexdigest()}")
    print(f"base unchanged: {R.sha256_file(BASE) == BASE_SHA}")
    print("post-write verification: ELF prefix OK; cpio entries OK; post-initramfs bytes OK; "
          "all retained records OK; replaced+added entries OK")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except R.RepackError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)
