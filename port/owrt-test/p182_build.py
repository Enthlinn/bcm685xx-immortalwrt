#!/usr/bin/env python3
"""Build TAG p182 (M8-WF2 Phase 2 integrated image: p181 + W2 templates + W4 tweaks).

Base : port/owrt-test/k618p181.elf  (sha256 b6f6146e...d4e8, verified)
DTB  : rebuilt from port/owrt-test/logs/p180d.dts (loglevel=4, no ignore_loglevel;
       same bytes as k618p181.dtb / k618p180d.dtb, sha256 910816d4...929c5).

Only the initramfs cpio region is rebuilt:
  * every unchanged entry keeps its exact raw newc record (byte-for-byte);
  * 4 etc/wifi/hostapd-*.conf templates are replaced by the W2 recommended
    files (must be byte-identical in immortalwrt/files and wifi-userland/root,
    and match wifi-userland/MD5SUMS);
  * usr/sbin/wifi-autostart.sh is replaced (wl0 VHT80, wl2 HT20, wl1 best-effort
    alt-ch149 HT20, never stop / never touch nvram-unit1.txt);
  * etc/wifi/hostapd-5g-ch149-ht20.conf is appended for wl1 best-effort.
No entries are removed. Capacity is checked (31,570,436 B). Outputs
k618p182.elf, k618p182.dtb; refuses to overwrite existing p182 outputs.
Atomic writes; read-only import of repack_m3.py helpers.
"""
from __future__ import annotations

import argparse
import hashlib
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
BASE = HERE / "k618p181.elf"
DTB_DTS = HERE / "logs/p180d.dts"
OUT_ELF = HERE / "k618p182.elf"
OUT_DTB = HERE / "k618p182.dtb"

CANON_DIR = WORKSPACE / "immortalwrt/files/etc/wifi"
USERLAND_DIR = HERE / "wifi-userland/root/etc/wifi"
MD5SUMS = HERE / "wifi-userland/MD5SUMS"
MODULE_MTIME = 1797328469

BASE_SHA = "b6f6146eea4554e70d84b6c76df44991742c3770e1a0f9741b53032020add4e8"
DTB_SHA = "910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5"
DTB_SIZE = 7661
BASE_ENTRIES = 798
BASE_REAL = 797
BASE_STORED = 28657152

DHD_ENTRY = "lib/modules/6.18.69/dhd.ko"
NEW_DHD_SHA = "43536b941858f5a63139707efa6e7f4fcbe7f3d9fc4a48bf93b1a99dd022c986"
RC_LOCAL = "etc/rc.local"
OLD_AUTOSTART = "usr/sbin/wifi-autostart.sh"
NEW_ALT5G = "etc/wifi/hostapd-5g-ch149-ht20.conf"

# entry name -> (host file basename, expected md5 from wifi-userland/MD5SUMS)
TEMPLATES = {
    "etc/wifi/hostapd-5g-wpa2.conf": ("hostapd-5g-wpa2.conf", "5cd0a6429355bd2a6d81faea513c8bf9"),
    "etc/wifi/hostapd-5g.conf": ("hostapd-5g.conf", "d98d7d83732056ac928fc3eabeaa3bf7"),
    "etc/wifi/hostapd-wpa2.conf": ("hostapd-wpa2.conf", "0e0cf10c06df25fe73bdd331f9bd310e"),
    "etc/wifi/hostapd-2g.conf": ("hostapd-2g.conf", "8056ac5e335e267114134f0e438b2d7e"),
}

# Key entries that must remain raw-identical in the output.
KEY_RETAIN = [
    DHD_ENTRY,
    "etc/rc.local",
    "etc/modules.d/50-dhd",
    "etc/modules.d/40-bcm6858-drivers",
    "usr/sbin/start-wifi.sh",
    "usr/sbin/dropbear",
    "usr/lib/libcrypto.so.3",
    "usr/lib/libssl.so.3",
    "opt/wifi/native/bin/hostapd",
    "opt/wifi/native/bin/wpa_supplicant",
    "opt/wifi/native/bin/hostapd_cli",
    "etc/wlan/dhd/43684b0/rtecdc.bin",
    "etc/wlan/dhd/43684b0/nvram-unit0.txt",
    "etc/wlan/dhd/43684b0/nvram-unit1.txt",
    "etc/wlan/dhd/43684b0/nvram-unit2.txt",
    "lib/modules/6.18.69/xrdp_m3_probe.ko",
    "lib/modules/6.18.69/gbpmdiag.ko",
    "lib/modules/6.18.69/bcm_support_probe.ko",
    "lib/modules/6.18.69/bdmf_probe.ko",
    "lib/modules/6.18.69/bcm_lport_phys.ko",
    "etc/wifi/wpa_supplicant.conf",
]

WIFI_AUTOSTART = b"""#!/bin/sh
# M8-WF2 W4: boot-time WiFi autostart for BGW320 6.18 test image (TAG p182).
# Launched in background from /etc/rc.local (S95done); logs to /tmp/wifi-autostart.log.
# P1 guard: NEVER call "start-wifi.sh ... stop" here (wl2-in-bridge stop panics
# br_get_link_af_size_filtered). This script only starts APs.
LOG=/tmp/wifi-autostart.log
PW=bgwtest1234
ALT5G=/etc/wifi/hostapd-5g-ch149-ht20.conf

log() {
\tup=$(cut -d' ' -f1 /proc/uptime 2>/dev/null)
\techo "[wifi-autostart ${up:-?}] $*" >>"$LOG"
}

if [ ! -x /usr/sbin/start-wifi.sh ]; then
\tlog "ERROR: /usr/sbin/start-wifi.sh missing; abort"
\texit 1
fi

# kmodloader (S10) loads dhd before S95; wl0/wl1/wl2 appear together.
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

# Primary APs first: wl0 5G ch36 VHT80, wl2 2G ch6 HT20.
start_ap wl0 -m 5g -p "$PW" -C 36 -w 12
start_ap wl2 -m 2g -p "$PW" -C 6 -w 8

# wl1 is best-effort only: independent ch149 HT20 config; nvram-unit1.txt untouched.
# Never let wl1 delay/block wl0/wl2; no stop path is used (P1 panic guard).
if [ -f "$ALT5G" ]; then
\tstart_ap wl1 -m 5g -c "$ALT5G" -p "$PW" -C 149 -w 8 || log "WARN: wl1 best-effort failed; continuing"
else
\tlog "WARN: wl1 alt config $ALT5G missing; skip"
fi

log "done"
exit 0
"""

ALT5G_CONF = b"""# /etc/wifi/hostapd-5g-ch149-ht20.conf -- wl1 best-effort alt ch149 HT20
# W2 left wl1 ch149 unverified (phone did not scan it; keep nvram-unit1.txt untouched).
# HT20 only: no ht_capab, no VHT/HE. start-wifi.sh -c renders interface/channel/ssid/pass.
interface=wl1
driver=nl80211
ctrl_interface=/var/run/hostapd
ssid=bgwtest
hw_mode=a
channel=149
country_code=US
ieee80211n=1
wmm_enabled=1
macaddr_acl=0
auth_algs=1
ignore_broadcast_ssid=0
wpa=2
wpa_passphrase=bgwtest1234
wpa_key_mgmt=WPA-PSK
rsn_pairwise=CCMP
"""


def md5(data: bytes) -> str:
    return hashlib.md5(data).hexdigest()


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
    with tempfile.TemporaryDirectory(prefix="p182dtb.") as td:
        out = Path(td) / "k618p182.dtb"
        proc = subprocess.run(["dtc", "-I", "dts", "-O", "dtb", "-o", str(out), str(DTB_DTS)],
                              capture_output=True, text=True)
        if proc.returncode != 0:
            raise R.RepackError(f"dtc failed rc={proc.returncode}: {proc.stderr.strip()}")
        dtb = out.read_bytes()
    if len(dtb) != DTB_SIZE or R.sha256_bytes(dtb) != DTB_SHA:
        raise R.RepackError(f"rebuilt DTB mismatch size={len(dtb)} sha={R.sha256_bytes(dtb)} want {DTB_SIZE}/{DTB_SHA}")
    return dtb


def load_template(entry_name: str) -> bytes:
    fname, want_md5 = TEMPLATES[entry_name]
    canon = CANON_DIR / fname
    user = USERLAND_DIR / fname
    if not canon.is_file() or not user.is_file():
        raise R.RepackError(f"template missing: {canon} / {user}")
    cdata = canon.read_bytes()
    udata = user.read_bytes()
    if cdata != udata:
        raise R.RepackError(f"template canonical != userland for {fname}")
    got = md5(cdata)
    if got != want_md5:
        raise R.RepackError(f"template md5 mismatch for {fname}: {got} != {want_md5}")
    line = f"{want_md5}  root/etc/wifi/{fname}"
    if line not in MD5SUMS.read_text().splitlines():
        raise R.RepackError(f"MD5SUMS missing expected line: {line}")
    active_keys = [ln.split("=", 1)[0].strip() for ln in cdata.decode().splitlines()
                   if ln.strip() and not ln.lstrip().startswith("#") and "=" in ln]
    bad = [k for k in active_keys if k.startswith(("ieee80211ax", "he_"))]
    if bad:
        raise R.RepackError(f"template {fname} unexpectedly enables HE: {bad}")
    return cdata


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()

    existing = [p for p in (OUT_ELF, OUT_DTB) if p.exists()]
    if existing:
        print("REFUSING: p182 output already exists: " + ", ".join(str(p) for p in existing), file=sys.stderr)
        return 2

    if not BASE.is_file() or R.sha256_file(BASE) != BASE_SHA:
        print(f"REFUSING: base {BASE} missing or sha != {BASE_SHA}", file=sys.stderr)
        return 2
    dtb = build_dtb()
    tmpl_data = {name: load_template(name) for name in TEMPLATES}

    base_prefix, base_payload = R.load_payload(BASE)
    base_entries, base_raw_end, base_raw_size, base_stored = R.inspect_archive(base_payload, str(BASE))
    real = [e for e in base_entries if e.name != R.TRAILER]
    if len(base_entries) != BASE_ENTRIES or len(real) != BASE_REAL or base_stored != BASE_STORED:
        print(f"REFUSING: unexpected p181 base layout entries={len(base_entries)} real={len(real)} stored={base_stored}",
              file=sys.stderr)
        return 2
    base_by_name = {}
    for e in real:
        if e.name in base_by_name:
            print(f"REFUSING: duplicate base entry {e.name!r}", file=sys.stderr)
            return 2
        base_by_name[e.name] = e

    for name in [OLD_AUTOSTART, *KEY_RETAIN, *TEMPLATES]:
        if name not in base_by_name:
            print(f"REFUSING: required base entry missing: {name}", file=sys.stderr)
            return 2
    if NEW_ALT5G in base_by_name:
        print(f"REFUSING: planned new entry already exists in base: {NEW_ALT5G}", file=sys.stderr)
        return 2

    # Verify p181 provenance in base before modifying it.
    base_data = base_payload
    dhd_e = base_by_name[DHD_ENTRY]
    if R.sha256_bytes(base_data[dhd_e.data_start:dhd_e.data_end]) != NEW_DHD_SHA:
        print("REFUSING: base dhd.ko is not the p181 W3 build", file=sys.stderr)
        return 2
    rc_e = base_by_name[RC_LOCAL]
    if b"wifi-autostart" not in base_data[rc_e.data_start:rc_e.data_end]:
        print("REFUSING: base rc.local lacks wifi-autostart hook", file=sys.stderr)
        return 2
    if base_by_name[OLD_AUTOSTART].size == 0:
        print("REFUSING: base autostart is empty", file=sys.stderr)
        return 2
    for name in (OLD_AUTOSTART, *TEMPLATES):
        if base_by_name[name].size == 0:
            print(f"REFUSING: empty base entry {name}", file=sys.stderr)
            return 2

    max_ino = max(e.fields[0] for e in real)
    next_ino = max_ino + 1

    def replace_entry(name: str, data: bytes, mode: int) -> tuple[bytes, int, bytes]:
        nonlocal next_ino
        e = base_by_name[name]
        fields = list(e.fields)
        fields[0] = next_ino
        fields[1] = mode
        fields[5] = MODULE_MTIME
        next_ino += 1
        raw = R.build_entry(name, data, template_fields=fields)
        return raw, fields[0], data

    replaced: dict[str, tuple[bytes, int, bytes]] = {}
    for name in TEMPLATES:
        raw, ino, data = replace_entry(name, tmpl_data[name], 0o100644)
        replaced[name] = (raw, ino, data)
    raw, ino, data = replace_entry(OLD_AUTOSTART, WIFI_AUTOSTART, 0o100755)
    replaced[OLD_AUTOSTART] = (raw, ino, data)

    added: dict[str, tuple[bytes, int, bytes]] = {}
    tpl_wifi = list(base_by_name["etc/wifi/hostapd-wpa2.conf"].fields)
    tpl_wifi[0] = next_ino
    tpl_wifi[1] = 0o100644
    tpl_wifi[5] = MODULE_MTIME
    next_ino += 1
    added[NEW_ALT5G] = (R.build_entry(NEW_ALT5G, ALT5G_CONF, template_fields=tpl_wifi),
                        tpl_wifi[0], ALT5G_CONF)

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
    got_entries, got_raw_end, got_raw_size, got_stored = R.inspect_archive(new_payload_bytes, "p182-in-memory")
    got_real = [e for e in got_entries if e.name != R.TRAILER]
    if len(got_entries) != BASE_ENTRIES + 1 or len(got_real) != BASE_REAL + 1:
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

    print("== p182_build.py verification (in-memory) ==")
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
    if len(re_entries) != BASE_ENTRIES + 1:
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
    for name in [*TEMPLATES, OLD_AUTOSTART]:
        e = re_by_name[name]
        print(f"  ~ {name} size {base_by_name[name].size} -> {e.size} mode={oct(e.fields[1])} ino={e.fields[0]} "
              f"sha256={R.sha256_bytes(rpl[e.data_start:e.data_end])}")
    print("added:")
    for name in (NEW_ALT5G,):
        e = re_by_name[name]
        print(f"  + {name} size={e.size} mode={oct(e.fields[1])} ino={e.fields[0]} mtime={e.fields[5]} "
              f"sha256={R.sha256_bytes(rpl[e.data_start:e.data_end])}")
    print("retained (key):")
    for name in KEY_RETAIN:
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
