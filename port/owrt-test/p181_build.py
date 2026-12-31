#!/usr/bin/env python3
"""Build TAG p181 (M8-WF2: W3 ready-poll dhd + W4 boot WiFi autostart).

Base : port/owrt-test/k618p180.elf  (sha256 fa0f2bc3...2b30b, verified)
DTB  : rebuilt from port/owrt-test/logs/p180d.dts (same loglevel=4 DTB as p180d,
       sha256 910816d4...929c5); never reads/writes /mnt/c/tftproot.

Only the initramfs cpio region is rebuilt:
  * every unchanged entry keeps its exact raw newc record (byte-for-byte);
  * etc/rc.local is replaced (same name/mode, new ino, launches autostart in bg);
  * lib/modules/6.18.69/dhd.ko is replaced by the W3 ready-poll build
    (port/wifi/dhd.ko sha256 43536b94...2c986);
  * etc/modules.d/50-dhd and usr/sbin/wifi-autostart.sh are appended.
No entries are removed. Capacity is checked (31,570,436 B). Outputs
k618p181.elf, k618p181.dtb; refuses to overwrite existing p181 outputs.
Atomic writes; read-only import of repack_m3.py helpers.
"""
from __future__ import annotations

import argparse
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import repack_m3 as R  # read-only helper import

WORKSPACE = Path("/home/enthlinn/BGW320")
HERE = WORKSPACE / "port/owrt-test"
BASE = HERE / "k618p180.elf"
DTB_DTS = HERE / "logs/p180d.dts"
OUT_ELF = HERE / "k618p181.elf"
OUT_DTB = HERE / "k618p181.dtb"

NEW_DHD = WORKSPACE / "port/wifi/dhd.ko"
MODULE_MTIME = 1797328469

BASE_SHA = "fa0f2bc372009bbe1938669a596be6e48687568e001ef0f47101a81c9102b30b"
NEW_DHD_SHA = "43536b941858f5a63139707efa6e7f4fcbe7f3d9fc4a48bf93b1a99dd022c986"
NEW_DHD_SIZE = 6362216
DTB_SHA = "910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5"
DTB_SIZE = 7661
BASE_ENTRIES = 796
BASE_REAL = 795
BASE_STORED = 28650496

DHD_ENTRY = "lib/modules/6.18.69/dhd.ko"
RC_LOCAL = "etc/rc.local"
NEW_DHD_MODULES = "etc/modules.d/50-dhd"
NEW_AUTOSTART = "usr/sbin/wifi-autostart.sh"

# Key WiFi production entries that must remain raw-identical in the output.
WIFI_PROD = [
    "usr/sbin/start-wifi.sh",
    "opt/wifi/native/bin/hostapd",
    "opt/wifi/native/bin/wpa_supplicant",
    "opt/wifi/native/bin/hostapd_cli",
    "usr/lib/libcrypto.so.3",
    "usr/lib/libssl.so.3",
    "etc/wifi/hostapd-wpa2.conf",
    "etc/wifi/hostapd-5g-wpa2.conf",
    "etc/wifi/hostapd-5g.conf",
    "etc/wifi/hostapd-2g.conf",
    "etc/wlan/dhd/43684b0/rtecdc.bin",
    "etc/modules.d/40-bcm6858-drivers",
]

RC_LOCAL_NEW = b"""# Put your custom commands here that should be executed once
# the system init finished. By default this file does nothing.

# M8-WF2 W4: start dhd-backed WiFi APs in background after boot.
# Log: /tmp/wifi-autostart.log; stop: /usr/sbin/wifi-autostart.sh is one-shot.
if [ -x /usr/sbin/wifi-autostart.sh ]; then
\t/usr/sbin/wifi-autostart.sh </dev/null >/dev/null 2>&1 &
fi

exit 0
"""

MODULES_D_50_DHD = b"dhd iface_name=wl dhd_mac_base=20:78:52:c9:7d:37\n"

WIFI_AUTOSTART = b"""#!/bin/sh
# M8-WF2 W4: boot-time WiFi autostart for BGW320 6.18 test image (TAG p181).
# Launched in background from /etc/rc.local (S95done); logs to /tmp/wifi-autostart.log.
LOG=/tmp/wifi-autostart.log
PW=bgwtest1234

log() {
\tup=$(cut -d' ' -f1 /proc/uptime 2>/dev/null)
\techo "[wifi-autostart ${up:-?}] $*" >>"$LOG"
}

if [ ! -x /usr/sbin/start-wifi.sh ]; then
\tlog "ERROR: /usr/sbin/start-wifi.sh missing; abort"
\texit 1
fi

# kmodloader (S10) loads dhd before S95; wl0 appears with the other radios.
i=0
while [ "$i" -lt 10 ]; do
\t[ -d /sys/class/net/wl0 ] && break
\tsleep 1
\ti=$((i + 1))
done
if [ ! -d /sys/class/net/wl0 ]; then
\tlog "ERROR: wl0 missing after 10s (dhd load failed? check lsmod/dmesg); abort"
\texit 1
fi
log "wl0 present after ${i}s wait"

start_ap() {
\tiface=$1; shift
\tif [ ! -d "/sys/class/net/$iface" ]; then
\t\tlog "WARN: $iface missing; skip"
\t\treturn 1
\tfi
\tlog "start $iface: start-wifi.sh -i $iface $* -b br-lan start"
\t/usr/sbin/start-wifi.sh -i "$iface" "$@" -b br-lan start >>"$LOG" 2>&1
\trc=$?
\tlog "start-wifi $iface rc=$rc"
\tif [ -f "/var/run/hostapd/$iface.pid" ]; then
\t\tlog "$iface hostapd pid=$(cat /var/run/hostapd/$iface.pid)"
\tfi
\treturn "$rc"
}

start_ap wl0 -m 5g -p "$PW" -C 36 -w 12
start_ap wl1 -m 5g -p "$PW" -C 149 -w 8
start_ap wl2 -m 2g -p "$PW" -C 6 -w 8
log "done"
exit 0
"""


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


def build_dtb() -> bytes:
    if not DTB_DTS.is_file():
        raise R.RepackError(f"missing DTB source {DTB_DTS}")
    dts = DTB_DTS.read_text()
    if "loglevel=4" not in dts or "ignore_loglevel" in dts:
        raise R.RepackError(f"{DTB_DTS}: expected loglevel=4 and no ignore_loglevel")
    with tempfile.TemporaryDirectory(prefix="p181dtb.") as td:
        out = Path(td) / "k618p181.dtb"
        proc = subprocess.run(["dtc", "-I", "dts", "-O", "dtb", "-o", str(out), str(DTB_DTS)],
                              capture_output=True, text=True)
        if proc.returncode != 0:
            raise R.RepackError(f"dtc failed rc={proc.returncode}: {proc.stderr.strip()}")
        dtb = out.read_bytes()
    if len(dtb) != DTB_SIZE or R.sha256_bytes(dtb) != DTB_SHA:
        raise R.RepackError(f"rebuilt DTB mismatch size={len(dtb)} sha={R.sha256_bytes(dtb)} want {DTB_SIZE}/{DTB_SHA}")
    return dtb


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()

    existing = [p for p in (OUT_ELF, OUT_DTB) if p.exists()]
    if existing:
        print("REFUSING: p181 output already exists: " + ", ".join(str(p) for p in existing), file=sys.stderr)
        return 2

    if not BASE.is_file() or R.sha256_file(BASE) != BASE_SHA:
        print(f"REFUSING: base {BASE} missing or sha != {BASE_SHA}", file=sys.stderr)
        return 2
    if not NEW_DHD.is_file() or R.sha256_file(NEW_DHD) != NEW_DHD_SHA or NEW_DHD.stat().st_size != NEW_DHD_SIZE:
        print(f"REFUSING: new dhd {NEW_DHD} missing or sha/size mismatch (want {NEW_DHD_SHA}/{NEW_DHD_SIZE})",
              file=sys.stderr)
        return 2
    new_dhd_data = NEW_DHD.read_bytes()
    if new_dhd_data[:4] != b"\x7fELF":
        print("REFUSING: new dhd is not ELF", file=sys.stderr)
        return 2

    dtb = build_dtb()

    base_prefix, base_payload = R.load_payload(BASE)
    base_entries, base_raw_end, base_raw_size, base_stored = R.inspect_archive(base_payload, str(BASE))
    real = [e for e in base_entries if e.name != R.TRAILER]
    if len(base_entries) != BASE_ENTRIES or len(real) != BASE_REAL or base_stored != BASE_STORED:
        print(f"REFUSING: unexpected p180 base layout entries={len(base_entries)} real={len(real)} stored={base_stored}",
              file=sys.stderr)
        return 2
    base_by_name = {}
    for e in real:
        if e.name in base_by_name:
            print(f"REFUSING: duplicate base entry {e.name!r}", file=sys.stderr)
            return 2
        base_by_name[e.name] = e

    for name in [RC_LOCAL, DHD_ENTRY, *WIFI_PROD]:
        if name not in base_by_name:
            print(f"REFUSING: required base entry missing: {name}", file=sys.stderr)
            return 2
    for name in (NEW_DHD_MODULES, NEW_AUTOSTART):
        if name in base_by_name:
            print(f"REFUSING: planned new entry already exists in base: {name}", file=sys.stderr)
            return 2
    for name in WIFI_PROD:
        e = base_by_name[name]
        if e.name.startswith("opt/wifi/native") and e.size == 0:
            print(f"REFUSING: empty WiFi file {name}", file=sys.stderr)
            return 2

    old_dhd = base_by_name[DHD_ENTRY]
    if old_dhd.size != 6357776:
        print(f"REFUSING: unexpected base dhd.ko size {old_dhd.size}", file=sys.stderr)
        return 2
    old_dhd_sha = R.sha256_bytes(base_payload[old_dhd.data_start:old_dhd.data_end])
    if old_dhd_sha != "d77e25da021e0cb6df14330953082297db88a59e0c867e15d2c34357a235f7e8":
        print("REFUSING: base embedded dhd.ko sha mismatch", file=sys.stderr)
        return 2
    old_rc = base_payload[base_by_name[RC_LOCAL].data_start:base_by_name[RC_LOCAL].data_end]
    if b"wifi-autostart" in old_rc:
        print("REFUSING: base rc.local already carries wifi-autostart", file=sys.stderr)
        return 2

    max_ino = max(e.fields[0] for e in real)
    next_ino = max_ino + 1

    def replace_entry(name: str, data: bytes, mode: int) -> tuple[bytes, int]:
        nonlocal next_ino
        e = base_by_name[name]
        fields = list(e.fields)
        fields[0] = next_ino
        fields[1] = mode
        fields[5] = MODULE_MTIME
        next_ino += 1
        return R.build_entry(name, data, template_fields=fields), next_ino - 1

    replaced: dict[str, tuple[bytes, int, bytes]] = {}
    rc_raw, rc_ino = replace_entry(RC_LOCAL, RC_LOCAL_NEW, 0o100664)
    replaced[RC_LOCAL] = (rc_raw, rc_ino, RC_LOCAL_NEW)
    dhd_raw, dhd_ino = replace_entry(DHD_ENTRY, new_dhd_data, 0o100664)
    replaced[DHD_ENTRY] = (dhd_raw, dhd_ino, new_dhd_data)

    added: dict[str, tuple[bytes, int, bytes]] = {}
    tpl_modules = list(base_by_name["etc/modules.d/40-bcm6858-drivers"].fields)
    tpl_modules[0] = next_ino; tpl_modules[1] = 0o100644; tpl_modules[5] = MODULE_MTIME
    next_ino += 1
    added[NEW_DHD_MODULES] = (R.build_entry(NEW_DHD_MODULES, MODULES_D_50_DHD, template_fields=tpl_modules),
                              tpl_modules[0], MODULES_D_50_DHD)
    tpl_script = list(base_by_name["usr/sbin/start-wifi.sh"].fields)
    tpl_script[0] = next_ino; tpl_script[1] = 0o100755; tpl_script[5] = MODULE_MTIME
    next_ino += 1
    added[NEW_AUTOSTART] = (R.build_entry(NEW_AUTOSTART, WIFI_AUTOSTART, template_fields=tpl_script),
                            tpl_script[0], WIFI_AUTOSTART)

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
        print(f"REFUSING: new padded size {new_size} exceeds capacity {R.CAPACITY} by {new_size - R.CAPACITY}",
              file=sys.stderr)
        return 2
    gap_len = R.SIZE_OFF - (R.CPIO_START + new_size)
    if gap_len < 0 or R.CPIO_START + new_size > R.SIZE_OFF:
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
        raise R.RepackError(f"payload length changed {len(base_payload)} -> {len(new_payload)}")
    new_payload_bytes = bytes(new_payload)
    out_data = base_prefix + new_payload_bytes

    # In-memory verification before writing.
    got_entries, got_raw_end, got_raw_size, got_stored = R.inspect_archive(new_payload_bytes, "p181-in-memory")
    got_real = [e for e in got_entries if e.name != R.TRAILER]
    if len(got_entries) != BASE_ENTRIES + 2 or len(got_real) != BASE_REAL + 2:
        raise R.RepackError("verification failed: entry count mismatch")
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
        if R.sha256_bytes(new_payload_bytes[e.data_start:e.data_end]) != R.sha256_bytes(data):
            raise R.RepackError(f"verification failed: data sha mismatch for {name!r}")
        if e.size != len(data):
            raise R.RepackError(f"verification failed: data size mismatch for {name!r}")
    for name in WIFI_PROD:
        if got_by_name[name].raw != base_by_name[name].raw:
            raise R.RepackError(f"verification failed: WiFi/dep entry changed: {name}")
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

    print("== p181_build.py verification (in-memory) ==")
    print("ELF prefix OK")
    print("kernel prefix OK")
    print("cpio entries OK")
    print("post-initramfs bytes OK")
    print("all unchanged entries raw-identical OK")
    print("WiFi/SSH/xrdp/dependency entries retained OK")
    print("no duplicate names OK")
    print("OK")

    if args.dry_run:
        print("DRY RUN: no files written")
        print(f"new archive: entries={len(got_entries)} real={len(got_real)} raw={len(new_archive)} "
              f"padded={new_size} capacity={R.CAPACITY} slack={R.CAPACITY - new_size}")
        return 0

    atomic_write(OUT_ELF, out_data)
    if R.sha256_file(OUT_ELF) != R.sha256_bytes(out_data):
        raise R.RepackError(f"readback sha mismatch for {OUT_ELF}")
    atomic_write(OUT_DTB, dtb)
    if R.sha256_file(OUT_DTB) != R.sha256_bytes(dtb):
        raise R.RepackError(f"dtb readback sha mismatch for {OUT_DTB}")

    # Re-read written ELF and re-validate end-to-end.
    rp, rpl = R.load_payload(OUT_ELF)
    re_entries, re_raw_end, re_raw_size, re_stored = R.inspect_archive(rpl, str(OUT_ELF))
    if rp != base_prefix or re_stored != new_size or re_raw_size != len(new_archive):
        raise R.RepackError("post-write verification failed: prefix/size")
    if len(re_entries) != BASE_ENTRIES + 2:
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
        if e.raw != raw or e.size != len(data) or R.sha256_bytes(rpl[e.data_start:e.data_end]) != R.sha256_bytes(data):
            raise R.RepackError(f"post-write verification failed for {name!r}")
    for name in WIFI_PROD:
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
    for name in (RC_LOCAL, DHD_ENTRY):
        e = re_by_name[name]
        print(f"  ~ {name} size {base_by_name[name].size} -> {e.size} mode={oct(e.fields[1])} ino={e.fields[0]} "
              f"sha256={R.sha256_bytes(rpl[e.data_start:e.data_end])}")
    print("added:")
    for name in (NEW_DHD_MODULES, NEW_AUTOSTART):
        e = re_by_name[name]
        print(f"  + {name} size={e.size} mode={oct(e.fields[1])} ino={e.fields[0]} mtime={e.fields[5]} "
              f"sha256={R.sha256_bytes(rpl[e.data_start:e.data_end])}")
    print("retained (key):")
    for name in (DHD_ENTRY, "lib/modules/6.18.69/gbpmdiag.ko", "lib/modules/6.18.69/xrdp_m3_probe.ko",
                 "lib/modules/6.18.69/bcm_support_probe.ko", "lib/modules/6.18.69/bdmf_probe.ko",
                 "lib/modules/6.18.69/bcm_lport_phys.ko", "usr/sbin/dropbear", "usr/lib/libcrypto.so.3",
                 "usr/lib/libssl.so.3", "opt/wifi/native/bin/hostapd", "opt/wifi/native/bin/wpa_supplicant",
                 "opt/wifi/native/bin/hostapd_cli", "usr/sbin/start-wifi.sh", NEW_DHD_MODULES,
                 "etc/wlan/dhd/43684b0/rtecdc.bin"):
        if name in re_by_name:
            e = re_by_name[name]
            print(f"  = {name} size={e.size} sha256={R.sha256_bytes(rpl[e.data_start:e.data_end])}")
    print(f"new archive: entries={len(re_entries)} real={len(re_real)} raw={re_raw_size} padded={re_stored} "
          f"capacity={R.CAPACITY} slack={R.CAPACITY - re_stored}")
    print(f"__initramfs_size: {base_stored} -> {re_stored} (offset {R.SIZE_OFF})")
    print(f"output: {OUT_ELF} size={OUT_ELF.stat().st_size} sha256={R.sha256_file(OUT_ELF)}")
    print(f"dtb:    {OUT_DTB} size={OUT_DTB.stat().st_size} sha256={R.sha256_file(OUT_DTB)}")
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
