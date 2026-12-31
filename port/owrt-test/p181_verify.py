#!/usr/bin/env python3
"""Standalone independent verifier for TAG p181 (no repack_m3 import).

Re-parses the newc cpio archives of k618p180.elf and k618p181.elf from scratch,
checks the ELF payload invariants, record identity of all unchanged entries,
embedded module hashes, W4 file contents/modes, DTB loglevel=4, and new dhd
modinfo compatibility (vermagic/depends/params). Prints one PASS/FAIL per check
and OVERALL PASS/FAIL. Read-only.
"""
from __future__ import annotations

import hashlib
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

WS = Path("/home/enthlinn/BGW320")
HERE = WS / "port/owrt-test"
BASE = HERE / "k618p180.elf"
NEW = HERE / "k618p181.elf"
NEW_DTB = HERE / "k618p181.dtb"
DTS = HERE / "logs/p180d.dts"
NEW_DHD = WS / "port/wifi/dhd.ko"

ELF_OFF = 0x1000
CPIO_START = 10576732
SIZE_OFF = 42147168
CAPACITY = 31570436
TRAILER = "TRAILER!!!"
BASE_SHA = "fa0f2bc372009bbe1938669a596be6e48687568e001ef0f47101a81c9102b30b"
NEW_ELF_SHA = "b6f6146eea4554e70d84b6c76df44991742c3770e1a0f9741b53032020add4e8"
OLD_DHD_SHA = "d77e25da021e0cb6df14330953082297db88a59e0c867e15d2c34357a235f7e8"
NEW_DHD_SHA = "43536b941858f5a63139707efa6e7f4fcbe7f3d9fc4a48bf93b1a99dd022c986"
DTB_SHA = "910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5"
XRDP_SHA = "85d7eacad80cac6bb401f7b53fb4fe14105d336e2b82e43587f5b209d99ff255"
GBPMDIAG_SHA = "590f1104c5cbc71f0c442e2aa495fc9fddab28c8ca7370b6d59a6b65d42dd3dc"

checks = []


def ck(name: str, cond: bool, detail: str = "") -> bool:
    checks.append((name, bool(cond), detail))
    print(f"[{'PASS' if cond else 'FAIL'}] {name}" + (f" — {detail}" if detail else ""))
    return bool(cond)


def sha(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def align4(n: int) -> int:
    return (n + 3) & ~3


def align512(n: int) -> int:
    return (n + 511) & ~511


def parse_cpio(payload: bytes):
    off = CPIO_START
    entries = []
    end = len(payload)
    while off < end:
        assert payload[off:off + 6] in (b"070701", b"070702"), f"bad magic at {off}"
        hdr = payload[off:off + 110]
        assert len(hdr) == 110
        f = [int(hdr[6 + i * 8:14 + i * 8], 16) for i in range(13)]
        namesz = f[11]
        name = payload[off + 110:off + 110 + namesz - 1].decode("utf-8", "surrogateescape")
        data_start = align4(off + 110 + namesz)
        size = f[6]
        data_end = data_start + size
        raw_end = align4(data_end)
        raw = payload[off:raw_end]
        entries.append({
            "off": off, "ino": f[0], "mode": f[1], "uid": f[2], "gid": f[3],
            "nlink": f[4], "mtime": f[5], "size": size, "fields": f,
            "name": name, "data_start": data_start, "data_end": data_end,
            "raw_start": off, "raw_end": raw_end, "raw": raw,
            "data": payload[data_start:data_end],
        })
        off = raw_end
        if name == TRAILER:
            break
    return entries


def load(path: Path):
    data = path.read_bytes()
    assert data[:4] == b"\x7fELF"
    prefix = data[:ELF_OFF]
    payload = data[ELF_OFF:]
    return data, prefix, payload


def main() -> int:
    # --- files / checksums
    base_data, base_prefix, base_pl = load(BASE)
    new_data, new_prefix, new_pl = load(NEW)
    ck("k618p180.elf unchanged sha256", sha(base_data) == BASE_SHA, sha(base_data))
    ck("k618p181.elf sha256 == recorded", sha(new_data) == NEW_ELF_SHA, sha(new_data))
    ck("k618p181.elf size == 43,425,800", len(new_data) == 43425800, str(len(new_data)))
    ck("p181 ELF prefix (0x1000) == p180", new_prefix == base_prefix)
    ck("payload lengths identical", len(new_pl) == len(base_pl), f"{len(base_pl)}")
    ck("kernel payload 0..CPIO_START identical", new_pl[:CPIO_START] == base_pl[:CPIO_START], f"{CPIO_START} B")
    ck("post-initramfs bytes identical", new_pl[SIZE_OFF + 8:] == base_pl[SIZE_OFF + 8:],
       f"{len(new_pl) - (SIZE_OFF + 8)} B")

    # --- DTB
    dtb = NEW_DTB.read_bytes()
    ck("k618p181.dtb sha256 == p180d dtb", sha(dtb) == DTB_SHA, sha(dtb))
    ck("k618p181.dtb size == 7661", len(dtb) == 7661, str(len(dtb)))
    dts = DTS.read_text()
    ck("DTB source has loglevel=4", "loglevel=4" in dts)
    ck("DTB source lacks ignore_loglevel", "ignore_loglevel" not in dts)
    ck("DTB source lacks earlycon log spam? (earlycon left as p180d)", "earlycon" in dts,
       "same as p180d; loglevel=4 keeps console quiet")

    # --- parse archives
    base_entries = parse_cpio(base_pl)
    new_entries = parse_cpio(new_pl)
    base_real = [e for e in base_entries if e["name"] != TRAILER]
    new_real = [e for e in new_entries if e["name"] != TRAILER]
    ck("base archive entries 796 (real 795)", len(base_entries) == 796 and len(base_real) == 795,
       f"{len(base_entries)}/{len(base_real)}")
    ck("p181 archive entries 798 (real 797)", len(new_entries) == 798 and len(new_real) == 797,
       f"{len(new_entries)}/{len(new_real)}")
    ck("p181 trailer last and single", sum(e["name"] == TRAILER for e in new_entries) == 1
       and new_entries[-1]["name"] == TRAILER)
    ck("p181 unique entry names", len({e["name"] for e in new_real}) == len(new_real))
    ck("p181 unique inode numbers", len({e["ino"] for e in new_real}) == len(new_real))
    ck("p181 no base entry removed", {e["name"] for e in base_real} <= {e["name"] for e in new_real},
       f"added-only delta = {sorted({e['name'] for e in new_real} - {e['name'] for e in base_real})}")

    new_by = {e["name"]: e for e in new_real}
    base_by = {e["name"]: e for e in base_real}

    # --- archive size / zero padding / gap / size field
    raw_end = new_entries[-1]["raw_end"]
    raw_size = raw_end - CPIO_START
    padded = align512(raw_size)
    stored = struct.unpack_from("<Q", new_pl, SIZE_OFF)[0]
    ck("p181 raw archive size == 28,656,720", raw_size == 28656720, str(raw_size))
    ck("p181 padded size == 28,657,152", padded == 28657152 and stored == padded, str(stored))
    ck("p181 fits capacity 31,570,436", padded <= CAPACITY, f"slack={CAPACITY - padded}")
    ck("p181 archive padding zeros", new_pl[CPIO_START + raw_size:CPIO_START + padded] == b"\x00" * (padded - raw_size))
    gap = SIZE_OFF - (CPIO_START + padded)
    ck("p181 gap zeros", gap > 0 and new_pl[CPIO_START + padded:SIZE_OFF] == b"\x00" * gap, f"gap={gap}")
    ck("__initramfs_size 28650496 -> 28657152",
       struct.unpack_from("<Q", base_pl, SIZE_OFF)[0] == 28650496 and stored == 28657152)

    # --- record identity: all base entries except the two replaced must be raw-identical
    replaced_names = {"etc/rc.local", "lib/modules/6.18.69/dhd.ko"}
    kept = [e for e in base_real if e["name"] not in replaced_names]
    bad = [e["name"] for e in kept if new_by[e["name"]]["raw"] != e["raw"]]
    ck("all 793 unchanged entries raw byte-identical (order/fields/mode/mtime)", not bad and len(kept) == 793,
       f"kept={len(kept)} mismatches={len(bad)}")
    added_names = ["etc/modules.d/50-dhd", "usr/sbin/wifi-autostart.sh"]
    ck("two new entries appended", all(n in new_by for n in added_names))
    ck("all unchanged entries remain in original relative order",
       [e["name"] for e in new_real if e["name"] not in added_names and e["name"] not in replaced_names]
       == [e["name"] for e in base_real if e["name"] not in replaced_names])

    # --- replaced / added entries
    dhd = new_by["lib/modules/6.18.69/dhd.ko"]
    ck("embedded dhd.ko == new W3 dhd (sha/size)", sha(dhd["data"]) == NEW_DHD_SHA
       and dhd["size"] == 6362216 and sha(NEW_DHD.read_bytes()) == NEW_DHD_SHA,
       f"size={dhd['size']} sha={sha(dhd['data'])}")
    ck("embedded dhd.ko differs from old p180 baseline", sha(dhd["data"]) != OLD_DHD_SHA
       and sha(base_by["lib/modules/6.18.69/dhd.ko"]["data"]) == OLD_DHD_SHA)
    ck("dhd.ko cpio mode 0664, ino 1520", dhd["mode"] == 0o100664 and dhd["ino"] == 1520,
       oct(dhd["mode"]))
    rc = new_by["etc/rc.local"]
    ck("rc.local mode 0664 preserved", rc["mode"] == 0o100664 and rc["ino"] == 1519)
    rc_txt = rc["data"].decode()
    ck("rc.local backgrounds wifi-autostart.sh", "/usr/sbin/wifi-autostart.sh </dev/null >/dev/null 2>&1 &" in rc_txt
       and rc_txt.rstrip().endswith("exit 0"))
    mod = new_by["etc/modules.d/50-dhd"]
    ck("50-dhd exact options line", mod["data"] == b"dhd iface_name=wl dhd_mac_base=20:78:52:c9:7d:37\n"
       and mod["mode"] == 0o100644 and mod["ino"] == 1521, mod["data"].decode().strip())
    auto = new_by["usr/sbin/wifi-autostart.sh"]
    auto_txt = auto["data"].decode()
    ck("wifi-autostart.sh mode 0755 ino 1522", auto["mode"] == 0o100755 and auto["ino"] == 1522)
    ck("wifi-autostart.sh syntax OK (/bin/sh -n)", subprocess.run(["/bin/sh", "-n"], input=auto["data"]).returncode == 0)
    ck("wifi-autostart.sh starts wl0 5g ch36 bgwtest1234", "start_ap wl0 -m 5g -p \"$PW\" -C 36 -w 12" in auto_txt
       and "PW=bgwtest1234" in auto_txt)
    ck("rc.local syntax OK (/bin/sh -n)", subprocess.run(["/bin/sh", "-n"], input=rc["data"]).returncode == 0)

    # --- retained critical hashes / WiFi production / boot deps
    must = {
        "lib/modules/6.18.69/gbpmdiag.ko": (GBPMDIAG_SHA, 44640),
        "lib/modules/6.18.69/xrdp_m3_probe.ko": (XRDP_SHA, 1636240),
        "lib/modules/6.18.69/bcm_support_probe.ko": (None, 146504),
        "lib/modules/6.18.69/bdmf_probe.ko": (None, 340160),
        "lib/modules/6.18.69/bcm_lport_phys.ko": (None, 1703504),
        "usr/sbin/dropbear": (None, 238787),
        "usr/lib/libcrypto.so.3": (None, 4969440),
        "usr/lib/libssl.so.3": (None, 1095460),
        "opt/wifi/native/bin/hostapd": (None, 514281),
        "opt/wifi/native/bin/wpa_supplicant": (None, 473337),
        "opt/wifi/native/bin/hostapd_cli": (None, 45155),
        "usr/sbin/start-wifi.sh": (None, 14541),
        "etc/wlan/dhd/43684b0/rtecdc.bin": (None, 1957473),
        "etc/modules.d/40-bcm6858-drivers": (None, 29),
    }
    for name, (want, size) in must.items():
        e = new_by[name]
        ck(f"retained {name}", (want is None or sha(e["data"]) == want) and e["size"] == size,
           f"size={e['size']} sha={sha(e['data'])[:16]}…")
    wifi_dir = [e for e in new_real if e["name"].startswith("opt/wifi/native/")]
    base_wifi_dir = [e for e in base_real if e["name"].startswith("opt/wifi/native/")]
    ck("all /opt/wifi/native entries retained raw-identical", len(wifi_dir) == len(base_wifi_dir)
       and all(new_by[e["name"]]["raw"] == e["raw"] for e in base_wifi_dir), f"{len(wifi_dir)} entries")
    for name in ["etc/wifi/hostapd-wpa2.conf", "etc/wifi/hostapd-5g-wpa2.conf",
                 "etc/wifi/hostapd-5g.conf", "etc/wifi/hostapd-2g.conf"]:
        ck(f"retained {name}", name in new_by)
    ck("xrdp_m3_probe sha == p171-build record", sha(new_by["lib/modules/6.18.69/xrdp_m3_probe.ko"]["data"]) == XRDP_SHA)
    ck("dropbear init/config retained",
       all(n in new_by for n in ["etc/init.d/dropbear", "etc/rc.d/S19dropbear", "etc/config/dropbear"]))

    # --- modinfo checks for new dhd vs baseline
    with tempfile.TemporaryDirectory(prefix="p181chk.") as td:
        oldko = Path(td) / "old.ko"
        newko = Path(td) / "new.ko"
        oldko.write_bytes(base_by["lib/modules/6.18.69/dhd.ko"]["data"])
        newko.write_bytes(dhd["data"])

        def modinfo(field, p):
            r = subprocess.run(["modinfo", "-F", field, str(p)], capture_output=True, text=True)
            return r.stdout.strip() if r.returncode == 0 else f"ERR:{r.stderr.strip()}"

        for label, p in (("old", oldko), ("new", newko)):
            print(f"  modinfo {label}: vermagic={modinfo('vermagic', p)} | depends={modinfo('depends', p)}")
        ck("new dhd vermagic == 6.18.69 SMP mod_unload aarch64",
           modinfo("vermagic", newko) == "6.18.69 SMP mod_unload aarch64", modinfo("vermagic", newko))
        ck("new dhd vermagic == baseline", modinfo("vermagic", newko) == modinfo("vermagic", oldko))
        ck("new dhd depends == bcm_support_probe", modinfo("depends", newko) == "bcm_support_probe",
           modinfo("depends", newko))
        ck("new dhd depends == baseline", modinfo("depends", newko) == modinfo("depends", oldko))

        def parm_names(p):
            return sorted(line.split(":", 1)[0].strip() for line in modinfo("parm", p).splitlines() if line.strip())

        new_params = parm_names(newko)
        old_params = parm_names(oldko)
        ck("iface_name param retained", "iface_name" in new_params)
        ck("dhd_mac_base param retained", "dhd_mac_base" in new_params)
        ck("dhd parameter set identical to baseline", new_params == old_params,
           f"{len(new_params)} params")
        ck("w3-ready symbols present in new dhd binary (dhd_prot_wait_ready string)",
           b"dhd_prot_wait_ready" in dhd["data"] and b"dhd_prot_wait_ready" not in base_by["lib/modules/6.18.69/dhd.ko"]["data"])
        ck("new dhd symbol/string markers for log messages present",
           b"ctrl ring drained after %u ms" in dhd["data"] and b"timeout after %u ms (rd=%u wr=%u), continuing" in dhd["data"] and b"ctrl ring drained after %u ms" not in base_by["lib/modules/6.18.69/dhd.ko"]["data"])

    # --- result
    failed = [n for n, ok, _ in checks if not ok]
    print(f"\nchecks={len(checks)} passed={len(checks) - len(failed)} failed={len(failed)}")
    if failed:
        for n in failed:
            print(f"  FAILED: {n}")
        print("OVERALL FAIL")
        return 1
    print("OVERALL PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
