#!/usr/bin/env python3
"""Standalone independent verifier for TAG p182 (no repack_m3 import).

Re-parses the newc cpio archives of k618p181.elf and k618p182.elf from scratch,
checks ELF payload invariants, record identity of all unchanged entries,
embedded module hashes, W2 templates vs canonical/MD5SUMS, W4 autostart
constraints (wl0/wl2/wl1 best-effort, no stop, no nvram edits), and DTB.
Prints one PASS/FAIL per check and OVERALL PASS/FAIL. Read-only.
"""
from __future__ import annotations

import hashlib
import re
import struct
import subprocess
import sys
from pathlib import Path

WS = Path("/home/enthlinn/BGW320")
HERE = WS / "port/owrt-test"
BASE = HERE / "k618p181.elf"
NEW = HERE / "k618p182.elf"
NEW_DTB = HERE / "k618p182.dtb"
DTS = HERE / "logs/p180d.dts"
NEW_DHD = WS / "port/wifi/dhd.ko"
CANON = WS / "immortalwrt/files/etc/wifi"
USERLAND = HERE / "wifi-userland/root/etc/wifi"
MD5SUMS = HERE / "wifi-userland/MD5SUMS"

ELF_OFF = 0x1000
CPIO_START = 10576732
SIZE_OFF = 42147168
CAPACITY = 31570436
TRAILER = "TRAILER!!!"
BASE_SHA = "b6f6146eea4554e70d84b6c76df44991742c3770e1a0f9741b53032020add4e8"
NEW_ELF_SHA = "9e4b14eea02fd9730d3a7c9e4789a9bf9d1584b23f6b843b720b058c808abccc"
NEW_DHD_SHA = "43536b941858f5a63139707efa6e7f4fcbe7f3d9fc4a48bf93b1a99dd022c986"
DTB_SHA = "910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5"
XRDP_SHA = "85d7eacad80cac6bb401f7b53fb4fe14105d336e2b82e43587f5b209d99ff255"
GBPMDIAG_SHA = "590f1104c5cbc71f0c442e2aa495fc9fddab28c8ca7370b6d59a6b65d42dd3dc"

TEMPLATES = {
    "etc/wifi/hostapd-5g-wpa2.conf": ("hostapd-5g-wpa2.conf", "5cd0a6429355bd2a6d81faea513c8bf9",
                                       "6e7b171459f4fe321d3dcd10cef846a957395273d3e4ebdfa00e39f9b8c4a32d", 717, 1523),
    "etc/wifi/hostapd-5g.conf": ("hostapd-5g.conf", "d98d7d83732056ac928fc3eabeaa3bf7",
                                 "add08dc2f79a0e8b2b6a7045a94452b38eed25cfa20419903bf38b672af42ff0", 406, 1524),
    "etc/wifi/hostapd-wpa2.conf": ("hostapd-wpa2.conf", "0e0cf10c06df25fe73bdd331f9bd310e",
                                   "b715c2b804758b53418b60c968c162eabfb9abf1ffa06d14f3a704198d06b585", 385, 1525),
    "etc/wifi/hostapd-2g.conf": ("hostapd-2g.conf", "8056ac5e335e267114134f0e438b2d7e",
                                 "8dae3095423299e73ede100b5f9b2923aa471cded97545aa8f9528b3e0977fd2", 288, 1526),
}
AUTOSTART_SHA = "10a1197d00f274f0e83466f7811880fd43c6e072e35bc33bcc28ede81158d7fa"
ALT5G_SHA = "fa4521d6c13e3b66c41f05b9c3945d76109fd1d81a0a4e5003b6e1a555fb733d"

checks = []


def ck(name: str, cond: bool, detail: str = "") -> bool:
    checks.append((name, bool(cond), detail))
    print(f"[{'PASS' if cond else 'FAIL'}] {name}" + (f" — {detail}" if detail else ""))
    return bool(cond)


def sha(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def md5(b: bytes) -> str:
    return hashlib.md5(b).hexdigest()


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
    return data, data[:ELF_OFF], data[ELF_OFF:]


def main() -> int:
    base_data, base_prefix, base_pl = load(BASE)
    new_data, new_prefix, new_pl = load(NEW)
    ck("k618p181.elf unchanged sha256", sha(base_data) == BASE_SHA, sha(base_data))
    ck("k618p182.elf sha256 == recorded", sha(new_data) == NEW_ELF_SHA, sha(new_data))
    ck("k618p182.elf size == 43,425,800", len(new_data) == 43425800, str(len(new_data)))
    ck("p182 ELF prefix (0x1000) == p181", new_prefix == base_prefix)
    ck("payload lengths identical", len(new_pl) == len(base_pl), f"{len(base_pl)}")
    ck("kernel payload 0..CPIO_START identical", new_pl[:CPIO_START] == base_pl[:CPIO_START], f"{CPIO_START} B")
    ck("post-initramfs bytes identical", new_pl[SIZE_OFF + 8:] == base_pl[SIZE_OFF + 8:],
       f"{len(new_pl) - (SIZE_OFF + 8)} B")

    dtb = NEW_DTB.read_bytes()
    ck("k618p182.dtb sha256 == p180d/p181 dtb", sha(dtb) == DTB_SHA, sha(dtb))
    ck("k618p182.dtb size == 7661", len(dtb) == 7661, str(len(dtb)))
    ck("k618p182.dtb byte-identical to k618p181.dtb", dtb == (HERE / "k618p181.dtb").read_bytes())
    dts = DTS.read_text()
    ck("DTB source has loglevel=4", "loglevel=4" in dts)
    ck("DTB source lacks ignore_loglevel", "ignore_loglevel" not in dts)

    base_entries = parse_cpio(base_pl)
    new_entries = parse_cpio(new_pl)
    base_real = [e for e in base_entries if e["name"] != TRAILER]
    new_real = [e for e in new_entries if e["name"] != TRAILER]
    ck("base archive entries 798 (real 797)", len(base_entries) == 798 and len(base_real) == 797,
       f"{len(base_entries)}/{len(base_real)}")
    ck("p182 archive entries 799 (real 798)", len(new_entries) == 799 and len(new_real) == 798,
       f"{len(new_entries)}/{len(new_real)}")
    ck("p182 trailer last and single", sum(e["name"] == TRAILER for e in new_entries) == 1
       and new_entries[-1]["name"] == TRAILER)
    ck("p182 unique entry names", len({e["name"] for e in new_real}) == len(new_real))
    ck("p182 unique inode numbers", len({e["ino"] for e in new_real}) == len(new_real))
    ck("p182 no base entry removed", {e["name"] for e in base_real} <= {e["name"] for e in new_real},
       f"added-only delta = {sorted({e['name'] for e in new_real} - {e['name'] for e in base_real})}")

    new_by = {e["name"]: e for e in new_real}
    base_by = {e["name"]: e for e in base_real}

    raw_size = new_entries[-1]["raw_end"] - CPIO_START
    padded = align512(raw_size)
    stored = struct.unpack_from("<Q", new_pl, SIZE_OFF)[0]
    ck("p182 raw archive size == 28,658,552", raw_size == 28658552, str(raw_size))
    ck("p182 padded size == 28,658,688", padded == 28658688 and stored == padded, str(stored))
    ck("p182 fits capacity 31,570,436", padded <= CAPACITY, f"slack={CAPACITY - padded}")
    ck("p182 archive padding zeros", new_pl[CPIO_START + raw_size:CPIO_START + padded] == b"\x00" * (padded - raw_size))
    gap = SIZE_OFF - (CPIO_START + padded)
    ck("p182 gap zeros", gap > 0 and new_pl[CPIO_START + padded:SIZE_OFF] == b"\x00" * gap, f"gap={gap}")
    ck("__initramfs_size 28657152 -> 28658688",
       struct.unpack_from("<Q", base_pl, SIZE_OFF)[0] == 28657152 and stored == 28658688)

    replaced_names = set(TEMPLATES) | {"usr/sbin/wifi-autostart.sh"}
    added_names = ["etc/wifi/hostapd-5g-ch149-ht20.conf"]
    kept = [e for e in base_real if e["name"] not in replaced_names]
    bad = [e["name"] for e in kept if new_by[e["name"]]["raw"] != e["raw"]]
    ck("all 792 unchanged entries raw byte-identical (order/fields/mode/mtime)",
       not bad and len(kept) == 792, f"kept={len(kept)} mismatches={len(bad)}")
    ck("one new entry appended", all(n in new_by for n in added_names))
    ck("all unchanged entries remain in original relative order",
       [e["name"] for e in new_real if e["name"] not in added_names and e["name"] not in replaced_names]
       == [e["name"] for e in base_real if e["name"] not in replaced_names])

    # W2 templates: embedded data == canonical == userland == MD5SUMS, no active HE keys.
    for name, (fname, want_md5, want_sha, want_size, want_ino) in TEMPLATES.items():
        e = new_by[name]
        canon = (CANON / fname).read_bytes()
        user = (USERLAND / fname).read_bytes()
        ck(f"template {fname} embedded == canonical == userland",
           e["data"] == canon == user, f"size={e['size']} md5={md5(e['data'])}")
        ck(f"template {fname} md5/sha/size/ino/mode",
           md5(e["data"]) == want_md5 and sha(e["data"]) == want_sha and e["size"] == want_size
           and e["ino"] == want_ino and e["mode"] == 0o100644,
           f"size={e['size']} ino={e['ino']} md5={md5(e['data'])}")
        ck(f"template {fname} replaced changed data from p181",
           e["data"] != base_by[name]["data"])
        ck(f"template {fname} differs from old (no HE active keys)",
           not any(ln.split("=", 1)[0].strip().startswith(("ieee80211ax", "he_"))
                   for ln in e["data"].decode().splitlines()
                   if ln.strip() and not ln.lstrip().startswith("#") and "=" in ln))
        ck(f"MD5SUMS line for {fname}",
           f"{want_md5}  root/etc/wifi/{fname}" in MD5SUMS.read_text().splitlines())
    cfg5 = new_by["etc/wifi/hostapd-5g-wpa2.conf"]["data"].decode()
    ck("5g-wpa2 VHT80 fields present (n/HT40+/ac/VHT80 center42/wmm)",
       all(x in cfg5 for x in ("ieee80211n=1", "ht_capab=[HT40+]", "ieee80211ac=1",
                               "vht_oper_chwidth=1", "vht_oper_centr_freq_seg0_idx=42", "wmm_enabled=1")))
    cfg2 = new_by["etc/wifi/hostapd-wpa2.conf"]["data"].decode()
    ck("2g-wpa2 HT20 fields present (n/wmm, no ht_capab/ac)",
       "ieee80211n=1" in cfg2 and "wmm_enabled=1" in cfg2
       and "ht_capab" not in cfg2 and "ieee80211ac" not in cfg2)

    # W4 autostart script, P1 panic guard, wl1 best-effort alt config.
    auto = new_by["usr/sbin/wifi-autostart.sh"]
    atxt = auto["data"].decode()
    ck("wifi-autostart.sh sha/size/ino/mode",
       sha(auto["data"]) == AUTOSTART_SHA and auto["size"] == 1871
       and auto["ino"] == 1527 and auto["mode"] == 0o100755,
       f"size={auto['size']} ino={auto['ino']} sha={sha(auto['data'])}")
    ck("wifi-autostart.sh syntax OK (/bin/sh -n)",
       subprocess.run(["/bin/sh", "-n"], input=auto["data"]).returncode == 0)
    ck("autostart wl0 5g ch36 (5g-wpa2 VHT80)",
       'start_ap wl0 -m 5g -p "$PW" -C 36 -w 12' in atxt and "PW=bgwtest1234" in atxt)
    ck("autostart wl2 2g ch6 (wpa2 HT20)",
       'start_ap wl2 -m 2g -p "$PW" -C 6 -w 8' in atxt)
    ck("autostart wl1 best-effort alt ch149 HT20",
       'start_ap wl1 -m 5g -c "$ALT5G" -p "$PW" -C 149 -w 8 || log "WARN: wl1 best-effort failed; continuing"' in atxt)
    ck("autostart orders wl0 before wl2 before wl1",
       atxt.index("start_ap wl0") < atxt.index("start_ap wl2") < atxt.index("start_ap wl1"))
    active_lines = [ln for ln in atxt.splitlines() if ln.strip() and not ln.lstrip().startswith("#")]
    ck("autostart never invokes stop (P1 panic guard)",
       not any(re.search(r"(^|[\s;|&])stop($|[\s;|&])", ln) for ln in active_lines))
    ck("autostart never writes nvram/rtecdc",
       not any(("nvram" in ln or "rtecdc" in ln) for ln in active_lines))
    ck("autostart still passes -b br-lan (WARN-only when absent)",
       'start-wifi.sh -i "$iface" "$@" -b br-lan start' in atxt)
    ck("autostart waits for wl0 <=10s and logs uptime",
       'while [ "$i" -lt 10 ]' in atxt and "/proc/uptime" in atxt)

    alt = new_by["etc/wifi/hostapd-5g-ch149-ht20.conf"]
    alt_txt = alt["data"].decode()
    alt_keys = {}
    for ln in alt_txt.splitlines():
        if ln.strip() and not ln.lstrip().startswith("#") and "=" in ln:
            k, v = ln.split("=", 1)
            alt_keys[k.strip()] = v.strip()
    ck("alt-ch149 HT20 entry sha/size/ino/mode",
       sha(alt["data"]) == ALT5G_SHA and alt["size"] == 513
       and alt["ino"] == 1528 and alt["mode"] == 0o100644,
       f"size={alt['size']} ino={alt['ino']}")
    ck("alt-ch149 HT20 config interface=wl1 channel=149 hw_mode=a n=1 wmm=1 wpa2",
       alt_keys.get("interface") == "wl1" and alt_keys.get("channel") == "149"
       and alt_keys.get("hw_mode") == "a" and alt_keys.get("ieee80211n") == "1"
       and alt_keys.get("wmm_enabled") == "1" and alt_keys.get("wpa") == "2")
    ck("alt-ch149 HT20 has no VHT/HE/HT40 fields",
       not any(k.startswith(("ieee80211ac", "ieee80211ax", "he_", "vht_", "ht_capab")) for k in alt_keys))
    ck("base nvram-unit1 unchanged and not rewritten by p182",
       new_by["etc/wlan/dhd/43684b0/nvram-unit1.txt"]["raw"]
       == base_by["etc/wlan/dhd/43684b0/nvram-unit1.txt"]["raw"])

    dhd = new_by["lib/modules/6.18.69/dhd.ko"]
    ck("embedded dhd.ko == W3 ready build", sha(dhd["data"]) == NEW_DHD_SHA
       and dhd["size"] == 6362216 and sha(NEW_DHD.read_bytes()) == NEW_DHD_SHA,
       f"size={dhd['size']} sha={sha(dhd['data'])}")
    rc = new_by["etc/rc.local"]
    rc_txt = rc["data"].decode()
    ck("rc.local unchanged from p181 with background autostart hook",
       rc["raw"] == base_by["etc/rc.local"]["raw"]
       and "/usr/sbin/wifi-autostart.sh </dev/null >/dev/null 2>&1 &" in rc_txt)
    ck("rc.local syntax OK (/bin/sh -n)",
       subprocess.run(["/bin/sh", "-n"], input=rc["data"]).returncode == 0)
    mod = new_by["etc/modules.d/50-dhd"]
    ck("50-dhd unchanged exact options line",
       mod["raw"] == base_by["etc/modules.d/50-dhd"]["raw"]
       and mod["data"] == b"dhd iface_name=wl dhd_mac_base=20:78:52:c9:7d:37\n")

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
    ck("dropbear init/config retained",
       all(n in new_by for n in ["etc/init.d/dropbear", "etc/rc.d/S19dropbear", "etc/config/dropbear"]))
    ck("xrdp_m3_probe sha == p171-build record",
       sha(new_by["lib/modules/6.18.69/xrdp_m3_probe.ko"]["data"]) == XRDP_SHA)
    ck("performance-critical p181 dhd/rc.local/50-dhd retained",
       all(new_by[n]["raw"] == base_by[n]["raw"] for n in
           ("lib/modules/6.18.69/dhd.ko", "etc/rc.local", "etc/modules.d/50-dhd")))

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
