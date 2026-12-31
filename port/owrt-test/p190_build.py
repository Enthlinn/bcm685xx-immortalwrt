#!/usr/bin/env python3
"""p190_build.py -- BGW320-505 M8 p190 (WAN RJ45 port0) OpenWrt images.

Two variants, same base and same driven ko, only board.d differs:
  p190  (LAN role, default) : wan jack (lport0 -> m3lan0) joins br-lan
                               lan = m3lan0 m3lan1 m3lan4, 192.168.1.77/24
  p190w (WAN role)           : lan = m3lan1 m3lan4 (192.168.1.77/24)
                               wan = m3lan0 static 192.168.77.1/24 (dhcp switchable)

Base : k618p187.elf (P3/WiFi image: 60-xrdp-m3, 50-dhd, dhd.ko, wifi userland)
       sha256 4e59a08c71482c7ade885a33adc56d289a02e04a0508aaf8424647c4925ee64a
DTB  : k618p187.dtb (sha256 910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5)
       -- differs from p188/p189 dtb (621fdcc9...) only in bootargs:
          loglevel=4 (p187) vs ignore_loglevel (p189); p187 dtb kept as the
          conservative, already board-tested pairing with the p187 rootfs.
KO   : port/xrdp/xrdp_m3_probe.ko, p189 stripped ko (1664560 B,
       sha256 b748df56d519bfb83de611a16b70d9c572afccb53e699a4adbae750d00a3362b)

Overlay (port/owrt-test/p190_overlay, p190w_overlay):
  ~ etc/modules.d/60-xrdp-m3   (lport_ports=0x12 -> 0x13, nd_lport_mask=0x12 -> 0x13)
  ~ etc/board.d/02_network     (adds m3lan0; p190w also declares wan)
  x lib/modules/6.18.69/xrdp_m3_probe.ko (replaced by the p189 stripped ko)

Unchanged from base (verified raw-identical): 99-xrdp-m3-br-mac (pins br-lan MAC
to 20:78:52:c9:7d:3c = m3lan1, still in br-lan in both roles), etc/config/firewall
(already has zone wan with network 'wan'/'wan6', masq/mtu_fix, Allow-Ping,
Allow-DHCP-Renew and forwarding lan->wan), etc/config/dhcp, etc/rc.local,
50-dhd, dhd.ko, wifi userland, etc.

Only the initramfs cpio archive is rebuilt; every unchanged entry keeps its
original raw newc bytes.  Writes k618p190.elf/.dtb and k618p190w.elf/.dtb;
refuses to overwrite existing outputs or touch p187/p188/p189.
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

BASE = HERE / "k618p187.elf"
BASE_SHA = "4e59a08c71482c7ade885a33adc56d289a02e04a0508aaf8424647c4925ee64a"
BASE_ENTRIES = 801
BASE_REAL = 800
BASE_KO_SIZE = 1663752

BASE_DTB = HERE / "k618p187.dtb"
DTB_SHA = "910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5"
DTB_SIZE = 7661

KO = HERE.parent / "xrdp" / "xrdp_m3_probe.ko"
KO_SHA = "b748df56d519bfb83de611a16b70d9c572afccb53e699a4adbae750d00a3362b"
KO_SIZE = 1664560
KO_NAME = "lib/modules/6.18.69/xrdp_m3_probe.ko"

OTHERS = {
    "k618p188.elf": "27951f4519244cc13eda06015bb6ac79609bc071ab115b1f2cc01abdba6ed63e",
    "k618p188.dtb": "621fdcc94c82684f4c4a5bf59a97e72b30a73cd6d732ca8e8219a3e54f63cf15",
    "k618p189.elf": "31c11b29ec55b04422427fabfc86feeca6a3015764dbe622b1987a473e1923b5",
    "k618p189.dtb": "621fdcc94c82684f4c4a5bf59a97e72b30a73cd6d732ca8e8219a3e54f63cf15",
}

VARIANTS = [
    {
        "tag": "p190",
        "role": "LAN role (default)",
        "overlay": HERE / "p190_overlay",
        "elf": HERE / "k618p190.elf",
        "dtb": HERE / "k618p190.dtb",
    },
    {
        "tag": "p190w",
        "role": "WAN role",
        "overlay": HERE / "p190w_overlay",
        "elf": HERE / "k618p190w.elf",
        "dtb": HERE / "k618p190w.dtb",
    },
]

REPLACED = [
    "etc/modules.d/60-xrdp-m3",
    "etc/board.d/02_network",
    KO_NAME,
]
OVERLAY_FILES = [
    "etc/modules.d/60-xrdp-m3",
    "etc/board.d/02_network",
]

KEY_RETAIN = [
    "etc/uci-defaults/99-xrdp-m3-br-mac",
    "etc/config/firewall",
    "etc/config/dhcp",
    "etc/rc.local",
    "etc/modules.d/50-dhd",
    "etc/modules.d/40-bcm6858-drivers",
    "lib/modules/6.18.69/dhd.ko",
    "lib/modules/6.18.69/bcm_lport_phys.ko",
    "usr/sbin/wifi-autostart.sh",
    "usr/sbin/start-wifi.sh",
    "lib/functions/uci-defaults.sh",
    "bin/config_generate",
    "etc/board.d/99-default_network",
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


def norm(text: str) -> str:
    return " ".join(text.split())


def data_of(payload: bytes, entry) -> bytes:
    return payload[entry.data_start:entry.data_end]


def check_overlay(tag: str, role: str, mods: str, net: str) -> None:
    if "bcm_lport_phys" not in mods or "xrdp_m3_probe" not in mods:
        raise R.RepackError(f"{tag}: 60-xrdp-m3 missing module lines")
    for tok in ("lport_ports=0x13", "nd_lport_mask=0x13", "netdev_mode=1", "diag=0",
                "stage=3", "enable_writes=1", "phy_init=1", "phy_poll=60", "link_cfg=1"):
        if tok not in mods:
            raise R.RepackError(f"{tag}: 60-xrdp-m3 missing {tok!r}")
    if "lport_ports=0x12" in mods or "nd_lport_mask=0x12" in mods:
        raise R.RepackError(f"{tag}: 60-xrdp-m3 still has 0x12")
    nn = norm(net)
    if "192.168.1.77" not in net or "255.255.255.0" not in net:
        raise R.RepackError(f"{tag}: 02_network missing LAN 192.168.1.77/24")
    if tag == "p190":
        if "ucidef_set_interface \"lan\" device \"m3lan0 m3lan1 m3lan4\"" not in net:
            raise R.RepackError(f"{tag}: 02_network LAN set missing m3lan0 m3lan1 m3lan4")
        if '"wan"' in nn or "ucidef_set_interface \"wan\"" in net:
            raise R.RepackError(f"{tag}: LAN variant must not declare wan")
        if "m3lan1 m3lan4\"" in net and "m3lan0 m3lan1 m3lan4" not in net:
            raise R.RepackError(f"{tag}: 02_network LAN ports unexpected")
    else:
        if "ucidef_set_interface \"lan\" device \"m3lan1 m3lan4\"" not in net:
            raise R.RepackError(f"{tag}: 02_network LAN set missing m3lan1 m3lan4")
        if "ucidef_set_interface \"wan\" device \"m3lan0\"" not in net:
            raise R.RepackError(f"{tag}: 02_network WAN set missing m3lan0")
        if "protocol static ipaddr 192.168.77.1 netmask 255.255.255.0" not in nn:
            raise R.RepackError(f"{tag}: 02_network WAN static 192.168.77.1/24 missing")


def build_variant(v, base_prefix, base_payload, base_entries, real, base_by_name,
                  max_ino, now_mtime, ko_data) -> None:
    tag = v["tag"]
    out_elf = v["elf"]
    out_dtb = v["dtb"]
    print(f"\n==== p190_build.py variant {tag}: {v['role']} ====")
    overlay_data = {}
    for name in OVERLAY_FILES:
        f = v["overlay"] / name
        if not f.is_file():
            raise R.RepackError(f"{tag}: overlay file missing: {f}")
        overlay_data[name] = f.read_bytes()
    overlay_data[KO_NAME] = ko_data
    check_overlay(tag, v["role"], overlay_data["etc/modules.d/60-xrdp-m3"].decode(),
                  overlay_data["etc/board.d/02_network"].decode())

    next_ino = max_ino + 1
    replaced = {}
    for name in REPLACED:
        e = base_by_name[name]
        fields = list(e.fields)
        fields[0] = next_ino
        next_ino += 1
        fields[5] = now_mtime
        raw = R.build_entry(name, overlay_data[name], template_fields=fields)
        replaced[name] = (raw, fields[0], overlay_data[name])

    parts = []
    for e in base_entries:
        if e.name == R.TRAILER:
            continue
        if e.name in replaced:
            parts.append(replaced[e.name][0])
        else:
            parts.append(e.raw)
    parts.append(base_entries[-1].raw)
    new_archive = b"".join(parts)
    new_size = R.align512(len(new_archive))
    if new_size > R.CAPACITY:
        raise R.RepackError(f"{tag}: new padded size {new_size} exceeds capacity {R.CAPACITY}")
    gap_len = R.SIZE_OFF - (R.CPIO_START + new_size)
    if gap_len < 0:
        raise R.RepackError(f"{tag}: negative gap")

    new_payload = bytearray()
    new_payload += base_payload[:R.CPIO_START]
    new_payload += new_archive
    new_payload += b"\x00" * (new_size - len(new_archive))
    new_payload += b"\x00" * gap_len
    new_payload += (new_size).to_bytes(R.SIZE_FIELD_LEN, "little")
    new_payload += base_payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:]
    if len(new_payload) != len(base_payload):
        raise R.RepackError(f"{tag}: payload length changed {len(base_payload)} -> {len(new_payload)}")
    new_payload_bytes = bytes(new_payload)
    out_data = base_prefix + new_payload_bytes

    # --- in-memory verification ---
    got_entries, got_raw_end, got_raw_size, got_stored = R.inspect_archive(new_payload_bytes, tag)
    got_real = [e for e in got_entries if e.name != R.TRAILER]
    if len(got_entries) != BASE_ENTRIES or len(got_real) != BASE_REAL:
        raise R.RepackError(f"{tag}: entry count {len(got_entries)}/{len(got_real)}")
    if got_stored != new_size or got_raw_size != len(new_archive):
        raise R.RepackError(f"{tag}: size field/raw size mismatch")
    got_by_name = {}
    for e in got_real:
        if e.name in got_by_name:
            raise R.RepackError(f"{tag}: duplicate output entry {e.name!r}")
        got_by_name[e.name] = e
    for e in real:
        if e.name in replaced:
            continue
        de = got_by_name.get(e.name)
        if de is None or de.raw != e.raw or de.fields != e.fields:
            raise R.RepackError(f"{tag}: retained entry changed {e.name!r}")
    for name, (raw, ino, data) in replaced.items():
        e = got_by_name[name]
        if e.raw != raw or e.size != len(data) or sha256_bytes(data_of(new_payload_bytes, e)) != sha256_bytes(data):
            raise R.RepackError(f"{tag}: replaced entry mismatch {name!r}")
    for name in KEY_RETAIN:
        if got_by_name[name].raw != base_by_name[name].raw:
            raise R.RepackError(f"{tag}: key retained entry changed {name}")
    if new_payload_bytes[R.SIZE_OFF + R.SIZE_FIELD_LEN:] != base_payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:]:
        raise R.RepackError(f"{tag}: post-initramfs bytes changed")
    if new_payload_bytes[:R.CPIO_START] != base_payload[:R.CPIO_START]:
        raise R.RepackError(f"{tag}: pre-cpio payload changed")
    if new_payload_bytes[R.CPIO_START + new_size:R.SIZE_OFF] != b"\x00" * gap_len:
        raise R.RepackError(f"{tag}: gap not zero")
    if new_payload_bytes[R.CPIO_START + len(new_archive):R.CPIO_START + new_size] != b"\x00" * (new_size - len(new_archive)):
        raise R.RepackError(f"{tag}: padding not zero")
    if out_data[:4] != b"\x7fELF" or out_data[:R.ELF_OFF] != base_prefix:
        raise R.RepackError(f"{tag}: ELF prefix changed")

    # --- write + independent readback ---
    dtb = BASE_DTB.read_bytes()
    atomic_write(out_elf, out_data)
    if R.sha256_file(out_elf) != sha256_bytes(out_data):
        raise R.RepackError(f"{tag}: readback sha mismatch for {out_elf}")
    atomic_write(out_dtb, dtb)
    if R.sha256_file(out_dtb) != sha256_bytes(dtb):
        raise R.RepackError(f"{tag}: readback sha mismatch for {out_dtb}")

    rp, rpl = R.load_payload(out_elf)
    re_entries, re_raw_end, re_raw_size, re_stored = R.inspect_archive(rpl, str(out_elf))
    re_real = [e for e in re_entries if e.name != R.TRAILER]
    re_by = {e.name: e for e in re_real}
    if rp != base_prefix or re_stored != new_size or re_raw_size != len(new_archive):
        raise R.RepackError(f"{tag}: post-write prefix/size mismatch")
    if len(re_entries) != BASE_ENTRIES or len(re_real) != BASE_REAL:
        raise R.RepackError(f"{tag}: post-write entry count mismatch")
    for e in real:
        if e.name in replaced:
            continue
        if re_by[e.name].raw != e.raw:
            raise R.RepackError(f"{tag}: post-write retained entry changed {e.name!r}")
    for name in REPLACED:
        e = re_by[name]
        if sha256_bytes(data_of(rpl, e)) != sha256_bytes(overlay_data[name]):
            raise R.RepackError(f"{tag}: post-write content mismatch {name!r}")
    for name in KEY_RETAIN:
        if re_by[name].raw != base_by_name[name].raw:
            raise R.RepackError(f"{tag}: post-write retained {name!r} changed")
    # explicit embedded-ko readback against the p189 ko file
    emb_ko = data_of(rpl, re_by[KO_NAME])
    if len(emb_ko) != KO_SIZE or sha256_bytes(emb_ko) != KO_SHA or emb_ko != ko_data:
        raise R.RepackError(f"{tag}: embedded ko readback mismatch (size={len(emb_ko)} sha={sha256_bytes(emb_ko)})")
    # explicit overlay readback text
    emb_mods = data_of(rpl, re_by["etc/modules.d/60-xrdp-m3"]).decode()
    emb_net = data_of(rpl, re_by["etc/board.d/02_network"]).decode()
    if "lport_ports=0x13 nd_lport_mask=0x13" not in emb_mods:
        raise R.RepackError(f"{tag}: readback 60-xrdp-m3 missing 0x13")
    if emb_net != overlay_data["etc/board.d/02_network"].decode():
        raise R.RepackError(f"{tag}: readback 02_network differs from overlay")
    if rpl[R.SIZE_OFF + R.SIZE_FIELD_LEN:] != base_payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:]:
        raise R.RepackError(f"{tag}: post-write post-initramfs mismatch")

    for name, want in OTHERS.items():
        p = HERE / name
        if p.is_file() and R.sha256_file(p) != want:
            raise R.RepackError(f"{tag}: earlier image changed: {name}")
    if R.sha256_file(BASE) != BASE_SHA:
        raise R.RepackError(f"{tag}: base image changed during build")

    print("in-memory verification: ELF prefix OK; cpio entries OK; post-initramfs bytes OK; "
          "all unchanged entries raw-identical OK; replaced entries OK")
    print("post-write readback: entry count OK; embedded ko OK; 60-xrdp-m3 / 02_network OK; "
          "key retained OK; base+p187/p188/p189 unchanged OK")
    print(f"base: {BASE} sha256={BASE_SHA}")
    print(f"overlay: {v['overlay']}")
    print(f"replaced ({len(replaced)}):")
    for name in REPLACED:
        e = re_by[name]
        print(f"  ~ {name} size {base_by_name[name].size} -> {e.size} mode={oct(e.fields[1])} "
              f"ino={e.fields[0]} sha256={sha256_bytes(data_of(rpl, e))}")
    print("embedded ko readback: name=%s size=%d sha256=%s (== stripped ko file: True)"
          % (KO_NAME, len(emb_ko), sha256_bytes(emb_ko)))
    print(f"60-xrdp-m3 readback: {norm(emb_mods)}")
    print("02_network readback:")
    for line in emb_net.splitlines():
        if line.startswith("ucidef_set_interface") or line.startswith("# ") and ("p190" in line or "m3lan" in line):
            print("  " + line)
    for name in ("etc/uci-defaults/99-xrdp-m3-br-mac", "etc/config/firewall", "etc/config/dhcp",
                 "etc/rc.local", "etc/modules.d/50-dhd", "lib/modules/6.18.69/dhd.ko",
                 "usr/sbin/wifi-autostart.sh", "lib/modules/6.18.69/bcm_lport_phys.ko"):
        e = re_by[name]
        print(f"  = {name} size={e.size} sha256={sha256_bytes(data_of(rpl, e))} (raw-identical to base: True)")
    print(f"archive: entries={len(re_entries)} real={len(re_real)} raw={re_raw_size} "
          f"padded={re_stored} capacity={R.CAPACITY} slack={R.CAPACITY - re_stored} "
          f"(base padded={base_payload and int.from_bytes(base_payload[R.SIZE_OFF:R.SIZE_OFF + R.SIZE_FIELD_LEN], 'little')})")
    print(f"__initramfs_size: {int.from_bytes(base_payload[R.SIZE_OFF:R.SIZE_OFF + R.SIZE_FIELD_LEN], 'little')}"
          f" -> {re_stored} (offset {R.SIZE_OFF})")
    print(f"output elf: {out_elf} size={out_elf.stat().st_size} "
          f"sha256={R.sha256_file(out_elf)} md5={hashlib.md5(out_elf.read_bytes()).hexdigest()}")
    print(f"output dtb: {out_dtb} size={out_dtb.stat().st_size} "
          f"sha256={R.sha256_file(out_dtb)} md5={hashlib.md5(dtb).hexdigest()}")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()

    existing = []
    for v in VARIANTS:
        for p in (v["elf"], v["dtb"]):
            if p.exists():
                existing.append(str(p))
    if existing:
        print("REFUSING: p190 output already exists: " + ", ".join(existing), file=sys.stderr)
        return 2
    if not BASE.is_file() or R.sha256_file(BASE) != BASE_SHA:
        print(f"REFUSING: base {BASE} missing or sha != {BASE_SHA}", file=sys.stderr)
        return 2
    if not BASE_DTB.is_file() or R.sha256_file(BASE_DTB) != DTB_SHA or BASE_DTB.stat().st_size != DTB_SIZE:
        print(f"REFUSING: base DTB {BASE_DTB} mismatch", file=sys.stderr)
        return 2
    if not KO.is_file() or R.sha256_file(KO) != KO_SHA or KO.stat().st_size != KO_SIZE:
        print(f"REFUSING: p189 ko {KO} missing or sha mismatch", file=sys.stderr)
        return 2
    for name, want in OTHERS.items():
        p = HERE / name
        if not p.is_file() or R.sha256_file(p) != want:
            print(f"REFUSING: earlier artifact missing/changed: {name}", file=sys.stderr)
            return 2

    base_prefix, base_payload = R.load_payload(BASE)
    base_entries, base_raw_end, base_raw_size, base_stored = R.inspect_archive(base_payload, str(BASE))
    real = [e for e in base_entries if e.name != R.TRAILER]
    if len(base_entries) != BASE_ENTRIES or len(real) != BASE_REAL:
        print(f"REFUSING: unexpected base layout entries={len(base_entries)} real={len(real)}", file=sys.stderr)
        return 2
    base_by_name = {}
    for e in real:
        if e.name in base_by_name:
            print(f"REFUSING: duplicate base entry {e.name!r}", file=sys.stderr)
            return 2
        base_by_name[e.name] = e
    for name in REPLACED + KEY_RETAIN:
        if name not in base_by_name:
            print(f"REFUSING: required base entry missing: {name}", file=sys.stderr)
            return 2
    for v in VARIANTS:
        for name in OVERLAY_FILES:
            if not (v["overlay"] / name).is_file():
                print(f"REFUSING: overlay file missing: {v['overlay'] / name}", file=sys.stderr)
                return 2

    # --- base invariants (facts checked on the real p187 image) ---
    fw_n = norm(data_of(base_payload, base_by_name["etc/config/firewall"]).decode())
    for needle in ("option name wan list network 'wan' list network 'wan6'",
                   "config forwarding option src lan option dest wan",
                   "option name Allow-Ping option src wan option proto icmp option icmp_type echo-request option family ipv4 option target ACCEPT"):
        if needle not in fw_n:
            print(f"REFUSING: base firewall invariant missing: {needle}", file=sys.stderr)
            return 2
    if "config flowtable" in fw_n:
        print("REFUSING: base firewall unexpectedly has config flowtable", file=sys.stderr)
        return 2
    mac_txt = data_of(base_payload, base_by_name["etc/uci-defaults/99-xrdp-m3-br-mac"]).decode()
    if "20:78:52:c9:7d:3c" not in mac_txt or "br-lan" not in mac_txt:
        print("REFUSING: base 99-xrdp-m3-br-mac does not pin br-lan MAC 7d:3c", file=sys.stderr)
        return 2
    old_mods = data_of(base_payload, base_by_name["etc/modules.d/60-xrdp-m3"]).decode()
    old_net = data_of(base_payload, base_by_name["etc/board.d/02_network"]).decode()
    if "lport_ports=0x12" not in old_mods or "nd_lport_mask=0x12" not in old_mods:
        print("REFUSING: base 60-xrdp-m3 is not p187 0x12 layout", file=sys.stderr)
        return 2
    if "m3lan1 m3lan4" not in old_net or "192.168.1.77" not in old_net:
        print("REFUSING: base 02_network is not p187 m3lan1 m3lan4 layout", file=sys.stderr)
        return 2
    if "xrdp_m3_probe" in data_of(base_payload, base_by_name["etc/modules.d/50-dhd"]).decode():
        print("REFUSING: base 50-dhd references xrdp_m3_probe", file=sys.stderr)
        return 2
    if "wifi-autostart" not in data_of(base_payload, base_by_name["etc/rc.local"]).decode():
        print("REFUSING: base rc.local lacks wifi-autostart hook", file=sys.stderr)
        return 2
    base_ko = base_by_name[KO_NAME]
    if base_ko.size != BASE_KO_SIZE:
        print(f"REFUSING: base ko size {base_ko.size} != {BASE_KO_SIZE}", file=sys.stderr)
        return 2

    print("== p190_build.py base checks ==")
    print(f"base: {BASE} entries={BASE_ENTRIES} real={BASE_REAL} raw={base_raw_size} padded={base_stored} "
          f"slack={R.CAPACITY - base_stored}")
    print(f"base firewall: zone 'wan' (network 'wan'/'wan6', masq/mtu_fix) + forwarding lan->wan + "
          f"Allow-Ping + Allow-DHCP-Renew present; no flowtable section -> no firewall overlay needed")
    print(f"base 99-xrdp-m3-br-mac: pins br-lan MAC 20:78:52:c9:7d:3c (kept; m3lan1 stays in br-lan in both roles)")
    print(f"base ko: {BASE_KO_SIZE} B -> replacing with p189 ko {KO_SIZE} B sha256={KO_SHA}")
    print(f"base dtb: {BASE_DTB.name} sha256={DTB_SHA} size={DTB_SIZE} (p187; p188/p189 dtb 621fdcc9 differ only in bootargs loglevel)")

    if args.dry_run:
        print("DRY RUN: no files written")
        return 0

    ko_data = KO.read_bytes()
    max_ino = max(e.fields[0] for e in real)
    # single mtime for all replaced entries in this run
    now_mtime = int(HERE.stat().st_mtime)
    for v in VARIANTS:
        build_variant(v, base_prefix, base_payload, base_entries, real, base_by_name,
                      max_ino, now_mtime, ko_data)
    print("\np190_build.py OK: k618p190.elf/.dtb (LAN role) + k618p190w.elf/.dtb (WAN role)")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except R.RepackError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)
