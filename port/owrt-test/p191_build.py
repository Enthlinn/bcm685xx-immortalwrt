#!/usr/bin/env python3
"""p191_build.py -- BGW320-505 M8 p191 / p191w production-closing images.

p191  = base k618p190.elf  (LAN role)  + p191 xrdp_m3_probe.ko + p191 bcm_lport_phys.ko
p191w = base k618p190w.elf (WAN role)  + same two rebuilt modules
DTB   = k618p190.dtb (sha256 910816d4..., md5 3e9ecab1...) copied to
        k618p191.dtb / k618p191w.dtb (unchanged: no bootargs change needed).

All overlay/userland entries (60-xrdp-m3, 02_network, 99-xrdp-m3-br-mac,
firewall, dhcp, rc.local, dhd, wifi scripts, ...) are kept RAW-IDENTICAL to
the board-validated p190 / p190w base.  Only two module entries are replaced:
  lib/modules/6.18.69/xrdp_m3_probe.ko
  lib/modules/6.18.69/bcm_lport_phys.ko
(no new module parameter is required: tx_diag defaults to 0, so the unchanged
60-xrdp-m3 enables all p191 fixes by default).

Writes k618p191.elf/.dtb and k618p191w.elf/.dtb; refuses to overwrite existing
outputs or touch any earlier image (p187..p190w).
"""
import hashlib
import os
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import repack_m3 as R  # noqa: E402

XRDP_KO = HERE.parent / "xrdp" / "xrdp_m3_probe.p191.ko"
LPORT_KO = HERE / "bcm_lport_phys.p191.ko"
KO_X_NAME = "lib/modules/6.18.69/xrdp_m3_probe.ko"
KO_L_NAME = "lib/modules/6.18.69/bcm_lport_phys.ko"
BASE_DTB = HERE / "k618p190.dtb"

VARIANTS = [
    {
        "tag": "p191",
        "base": HERE / "k618p190.elf",
        "base_sha": "9ebb17358d7ab3338b52a0eae065561bd59a1696c499628b3519cedbd960a66f",
        "elf": HERE / "k618p191.elf",
        "dtb": HERE / "k618p191.dtb",
    },
    {
        "tag": "p191w",
        "base": HERE / "k618p190w.elf",
        "base_sha": "ead2e6ee606505233ced50ba4913744f5e38bfc5b4e864513ffb8035cf86e07c",
        "elf": HERE / "k618p191w.elf",
        "dtb": HERE / "k618p191w.dtb",
    },
]

EXPECT = {
    "k618p187.elf": "4e59a08c71482c7ade885a33adc56d289a02e04a0508aaf8424647c4925ee64a",
    "k618p188.elf": "27951f4519244cc13eda06015bb6ac79609bc071ab115b1f2cc01abdba6ed63e",
    "k618p189.elf": "31c11b29ec55b04422427fabfc86feeca6a3015764dbe622b1987a473e1923b5",
    "k618p190.elf": "9ebb17358d7ab3338b52a0eae065561bd59a1696c499628b3519cedbd960a66f",
    "k618p190w.elf": "ead2e6ee606505233ced50ba4913744f5e38bfc5b4e864513ffb8035cf86e07c",
    "k618p190.dtb": "910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5",
}
KEY_KEEP = [
    "etc/modules.d/60-xrdp-m3",
    "etc/board.d/02_network",
    "etc/uci-defaults/99-xrdp-m3-br-mac",
    "etc/config/firewall",
    "etc/config/dhcp",
    "etc/rc.local",
    "etc/modules.d/50-dhd",
    "lib/modules/6.18.69/dhd.ko",
    "usr/sbin/wifi-autostart.sh",
    "lib/functions/uci-defaults.sh",
    "bin/config_generate",
]


def sha(b):
    return hashlib.sha256(b).hexdigest()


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


def build(v, ko_x, ko_l):
    tag = v["tag"]
    base = v["base"]
    if sha(base.read_bytes()) != v["base_sha"]:
        raise R.RepackError(f"{tag}: base {base.name} sha changed")
    if v["elf"].exists() or v["dtb"].exists():
        raise R.RepackError(f"{tag}: output exists, refusing to overwrite: {v['elf']}")
    base_prefix, base_payload = R.load_payload(base)
    entries, raw_end, raw_size, stored = R.inspect_archive(base_payload, str(base))
    real = [e for e in entries if e.name != R.TRAILER]
    by = {e.name: e for e in real}
    max_ino = max(e.fields[0] for e in real)
    now = int(HERE.stat().st_mtime)

    new_data = {KO_X_NAME: ko_x, KO_L_NAME: ko_l}
    replaced = {}
    nxt = max_ino + 1
    for name, data in new_data.items():
        e = by[name]
        fields = list(e.fields)
        fields[0] = nxt
        nxt += 1
        fields[5] = now
        raw = R.build_entry(name, data, template_fields=fields)
        replaced[name] = (raw, fields[0], data)

    parts = []
    for e in entries:
        if e.name == R.TRAILER:
            continue
        parts.append(replaced[e.name][0] if e.name in replaced else e.raw)
    parts.append(entries[-1].raw)
    new_archive = b"".join(parts)
    new_size = R.align512(len(new_archive))
    if new_size > R.CAPACITY:
        raise R.RepackError(f"{tag}: archive too large")
    gap = R.SIZE_OFF - (R.CPIO_START + new_size)
    if gap < 0:
        raise R.RepackError(f"{tag}: negative gap")
    payload = (base_payload[:R.CPIO_START] + new_archive +
               b"\x00" * (new_size - len(new_archive)) + b"\x00" * gap +
               new_size.to_bytes(R.SIZE_FIELD_LEN, "little") +
               base_payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:])
    if len(payload) != len(base_payload):
        raise R.RepackError(f"{tag}: payload length changed")
    out = base_prefix + payload

    # in-memory verification
    ge, g_raw_end, g_raw_size, g_stored = R.inspect_archive(payload, tag)
    greal = [e for e in ge if e.name != R.TRAILER]
    gby = {e.name: e for e in greal}
    if len(ge) != len(entries) or len(greal) != len(real):
        raise R.RepackError(f"{tag}: entry count changed")
    if g_stored != new_size or g_raw_size != len(new_archive):
        raise R.RepackError(f"{tag}: size field mismatch")
    for e in real:
        if e.name in replaced:
            continue
        if gby[e.name].raw != e.raw or gby[e.name].fields != e.fields:
            raise R.RepackError(f"{tag}: retained entry changed {e.name!r}")
    for name, (raw, ino, data) in replaced.items():
        g = gby[name]
        if g.raw != raw or g.size != len(data):
            raise R.RepackError(f"{tag}: replaced raw/size mismatch {name!r}")
        if sha(payload[g.data_start:g.data_end]) != sha(data):
            raise R.RepackError(f"{tag}: replaced content mismatch {name!r}")
    for name in KEY_KEEP:
        if gby[name].raw != by[name].raw:
            raise R.RepackError(f"{tag}: key overlay entry changed {name!r}")
    if payload[:R.CPIO_START] != base_payload[:R.CPIO_START] or \
       payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:] != base_payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:]:
        raise R.RepackError(f"{tag}: pre/post payload changed")
    if payload[R.CPIO_START + new_size:R.SIZE_OFF] != b"\x00" * gap:
        raise R.RepackError(f"{tag}: gap non-zero")

    dtb = BASE_DTB.read_bytes()
    atomic_write(v["elf"], out)
    atomic_write(v["dtb"], dtb)
    if sha(v["elf"].read_bytes()) != sha(out) or sha(v["dtb"].read_bytes()) != sha(dtb):
        raise R.RepackError(f"{tag}: post-write sha mismatch")

    # independent readback from disk
    rp, rpl = R.load_payload(v["elf"])
    re_, _, _, _ = R.inspect_archive(rpl, str(v["elf"]))
    re_real = [e for e in re_ if e.name != R.TRAILER]
    rby = {e.name: e for e in re_real}
    if rp != base_prefix or len(re_) != len(entries):
        raise R.RepackError(f"{tag}: readback prefix/count mismatch")
    for e in real:
        if e.name not in replaced and rby[e.name].raw != e.raw:
            raise R.RepackError(f"{tag}: readback retained entry changed {e.name!r}")
    emb_x = rpl[rby[KO_X_NAME].data_start:rby[KO_X_NAME].data_end]
    emb_l = rpl[rby[KO_L_NAME].data_start:rby[KO_L_NAME].data_end]
    if emb_x != ko_x or emb_l != ko_l:
        raise R.RepackError(f"{tag}: embedded module readback mismatch")

    print(f"==== {tag}: base={base.name} elf={v['elf'].name} ({len(out)} B) sha256={sha(out)}")
    print(f"     dtb={v['dtb'].name} ({len(dtb)} B) sha256={sha(dtb)}")
    print(f"     entries={len(ge)} real={len(greal)} raw={g_raw_size} padded={g_stored} slack={R.CAPACITY - g_stored}")
    print(f"     replaced {KO_X_NAME}: {by[KO_X_NAME].size} -> {gby[KO_X_NAME].size} sha256={sha(ko_x)}")
    print(f"     replaced {KO_L_NAME}: {by[KO_L_NAME].size} -> {gby[KO_L_NAME].size} sha256={sha(ko_l)}")
    for name in KEY_KEEP:
        g = rby[name]
        print(f"     = {name} size={g.size} sha256={sha(rpl[g.data_start:g.data_end])} (raw-identical to base: True)")
    mods = rpl[rby["etc/modules.d/60-xrdp-m3"].data_start:rby["etc/modules.d/60-xrdp-m3"].data_end].decode()
    for ln in mods.splitlines():
        if "xrdp_m3_probe" in ln:
            print(f"     60-xrdp-m3 xrdp line: {ln.strip()}")


def main():
    for name, want in EXPECT.items():
        p = HERE / name
        if not p.is_file() or sha(p.read_bytes()) != want:
            raise R.RepackError(f"earlier image changed/missing: {name}")
    ko_x = XRDP_KO.read_bytes()
    ko_l = LPORT_KO.read_bytes()
    print(f"input xrdp ko : {XRDP_KO.name} {len(ko_x)} B sha256={sha(ko_x)}")
    print(f"input lport ko: {LPORT_KO.name} {len(ko_l)} B sha256={sha(ko_l)}")
    for v in VARIANTS:
        build(v, ko_x, ko_l)
    for name, want in EXPECT.items():
        if sha((HERE / name).read_bytes()) != want:
            raise R.RepackError(f"earlier image changed after build: {name}")
    print("\np191_build.py OK: k618p191.elf/.dtb + k618p191w.elf/.dtb (base p190/p190w unchanged)")


if __name__ == "__main__":
    try:
        sys.exit(main())
    except R.RepackError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)
