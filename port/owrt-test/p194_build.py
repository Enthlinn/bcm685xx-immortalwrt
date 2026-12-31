#!/usr/bin/env python3
"""p194_build.py -- BGW320-505 M8 p194 / p194m (DP4 p194 fixes).

p194  = base k618p190.elf (LAN role) + p194 xrdp_m3_probe.ko
        + p191 bcm_lport_phys.ko (unchanged, board-validated in p191)
        + p194_overlay 60-xrdp-m3 (recycle_rings=1 ring34=0 feed_entries=2048)
p194m = same base/ko/lport + p194m_overlay 60-xrdp-m3 (lport_ports=0x1f
        nd_lport_mask=0x1f phy_init=0 phy_poll=0 link_cfg=1 netdev_mode=1
        diag=0 recycle_rings=1 ring34=0 feed_entries=2048)
DTB   = k618p190.dtb (sha256 910816d4...29c5) copied to k618p194.dtb/k618p194m.dtb.

Changes in p194 ko vs p192:
  - RX ISR end-clear race fix (RXQ0 + ring34 threaded handlers)
  - BBH diagnostic index mapping in m9_tx_test (lport0<->block4, lport4<->block0)
  - safe tx_test defaults: per-lport source MAC, board_ip=.77, tx_src_mac/tx_board_ip
  - short early loaded marker + version m3-2026-12-31-p194

Refuses to overwrite existing k618p194*.elf/.dtb and verifies earlier images
are intact. Does not touch M9, board, serial or TFTP.
"""
import hashlib
import os
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import repack_m3 as R  # noqa: E402

XRDP_KO = HERE.parent / "xrdp" / "xrdp_m3_probe.p194.ko"
LPORT_KO = HERE / "bcm_lport_phys.p191.ko"
KO_X_NAME = "lib/modules/6.18.69/xrdp_m3_probe.ko"
KO_L_NAME = "lib/modules/6.18.69/bcm_lport_phys.ko"
MODS_NAME = "etc/modules.d/60-xrdp-m3"
NET_NAME = "etc/board.d/02_network"
BASE_ELF = HERE / "k618p190.elf"
BASE_ELF_SHA = "9ebb17358d7ab3338b52a0eae065561bd59a1696c499628b3519cedbd960a66f"
BASE_DTB = HERE / "k618p190.dtb"
BASE_DTB_SHA = "910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5"
LPORT_SHA = "ab17a5c4b8701a276072c271fda3a61b740975ba6512d23928f67cb21c55ba4a"
XRDP_SHA = "d3b41648dde8fbbf68c9dc40a5ddb027bf4483517464be14d845fee327cffc05"

EXPECT = {
    "k618p187.elf": "4e59a08c71482c7ade885a33adc56d289a02e04a0508aaf8424647c4925ee64a",
    "k618p188.elf": "27951f4519244cc13eda06015bb6ac79609bc071ab115b1f2cc01abdba6ed63e",
    "k618p189.elf": "31c11b29ec55b04422427fabfc86feeca6a3015764dbe622b1987a473e1923b5",
    "k618p190.elf": BASE_ELF_SHA,
    "k618p190w.elf": "ead2e6ee606505233ced50ba4913744f5e38bfc5b4e864513ffb8035cf86e07c",
    "k618p190.dtb": BASE_DTB_SHA,
    "k618p191.elf": "057d3c523e7325ccd8a2252f93e919f0d20923d0b71629c1ba9a93a4fcb09525",
    "k618p191.dtb": BASE_DTB_SHA,
    "k618p192.elf": "70f7f1df717789a0eb79721e59f288492fd2075d678619f89af08d071212a360",
    "k618p192.dtb": BASE_DTB_SHA,
    "k618p192m.elf": "dcb7f26f1af55dda6c51060e05e648e389a8d7081d010243d8cf661a7180a75e",
    "k618p192m.dtb": BASE_DTB_SHA,
    "bcm_lport_phys.p191.ko": LPORT_SHA,
}
KEY_KEEP = [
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


def build_one(tag, overlay_name, out_elf, out_dtb, replace_net=False):
    overlay = HERE / overlay_name
    mods_file = overlay / MODS_NAME
    net_file = overlay / NET_NAME
    if not mods_file.is_file() or not net_file.is_file():
        raise R.RepackError(f"{tag}: {overlay_name} missing files")
    mods_data = mods_file.read_bytes()
    net_data = net_file.read_bytes()
    if net_data != (HERE / "p190_overlay" / NET_NAME).read_bytes():
        raise R.RepackError(f"{tag}: overlay 02_network differs from p190_overlay")
    if b"recycle_rings=1" not in mods_data or b"ring34=0" not in mods_data:
        raise R.RepackError(f"{tag}: overlay 60-xrdp-m3 missing recycle_rings=1 ring34=0")
    if out_elf.exists() or out_dtb.exists():
        raise R.RepackError(f"{tag}: output exists, refusing to overwrite: {out_elf}")
    ko_x = XRDP_KO.read_bytes()
    ko_l = LPORT_KO.read_bytes()
    print(f"==== {tag}: input xrdp {XRDP_KO.name} {len(ko_x)} B sha256={sha(ko_x)}")
    print(f"     input lport {LPORT_KO.name} {len(ko_l)} B sha256={sha(ko_l)}")
    print(f"     overlay {overlay_name}/60-xrdp-m3 {len(mods_data)} B sha256={sha(mods_data)}")
    for ln in mods_data.decode().splitlines():
        if "xrdp_m3_probe" in ln:
            print(f"       {ln.strip()}")

    base_prefix, base_payload = R.load_payload(BASE_ELF)
    entries, raw_end, raw_size, stored = R.inspect_archive(base_payload, str(BASE_ELF))
    real = [e for e in entries if e.name != R.TRAILER]
    by = {e.name: e for e in real}
    if base_payload[by[NET_NAME].data_start:by[NET_NAME].data_end] != net_data:
        raise R.RepackError(f"{tag}: base 02_network differs from p190_overlay")
    max_ino = max(e.fields[0] for e in real)
    now = int(HERE.stat().st_mtime)

    new_data = {KO_X_NAME: ko_x, KO_L_NAME: ko_l, MODS_NAME: mods_data}
    if replace_net:
        new_data[NET_NAME] = net_data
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
        if e.name in KEY_KEEP and gby[e.name].raw != by[e.name].raw:
            raise R.RepackError(f"{tag}: key overlay entry changed {e.name!r}")
    for name, (raw, ino, data) in replaced.items():
        g = gby[name]
        if g.raw != raw or g.size != len(data):
            raise R.RepackError(f"{tag}: replaced raw/size mismatch {name!r}")
        if sha(payload[g.data_start:g.data_end]) != sha(data):
            raise R.RepackError(f"{tag}: replaced content mismatch {name!r}")
    if payload[:R.CPIO_START] != base_payload[:R.CPIO_START] or \
       payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:] != base_payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:]:
        raise R.RepackError(f"{tag}: pre/post payload changed")
    if payload[R.CPIO_START + new_size:R.SIZE_OFF] != b"\x00" * gap:
        raise R.RepackError(f"{tag}: gap non-zero")

    dtb = BASE_DTB.read_bytes()
    if sha(dtb) != BASE_DTB_SHA:
        raise R.RepackError(f"{tag}: dtb sha mismatch")
    atomic_write(out_elf, out)
    atomic_write(out_dtb, dtb)
    if sha(out_elf.read_bytes()) != sha(out) or sha(out_dtb.read_bytes()) != sha(dtb):
        raise R.RepackError(f"{tag}: post-write sha mismatch")

    rp, rpl = R.load_payload(out_elf)
    re_, _, _, _ = R.inspect_archive(rpl, str(out_elf))
    re_real = [e for e in re_ if e.name != R.TRAILER]
    rby = {e.name: e for e in re_real}
    if rp != base_prefix or len(re_) != len(entries):
        raise R.RepackError(f"{tag}: readback prefix/count mismatch")
    for e in real:
        if e.name not in replaced and rby[e.name].raw != e.raw:
            raise R.RepackError(f"{tag}: readback retained entry changed {e.name!r}")
    emb_x = rpl[rby[KO_X_NAME].data_start:rby[KO_X_NAME].data_end]
    emb_l = rpl[rby[KO_L_NAME].data_start:rby[KO_L_NAME].data_end]
    emb_m = rpl[rby[MODS_NAME].data_start:rby[MODS_NAME].data_end]
    if emb_x != ko_x or emb_l != ko_l or emb_m != mods_data:
        raise R.RepackError(f"{tag}: embedded readback mismatch")

    print(f"==== {tag}: base={BASE_ELF.name} elf={out_elf.name} ({len(out)} B) sha256={sha(out)} md5={md5(out)}")
    print(f"     dtb={out_dtb.name} ({len(dtb)} B) sha256={sha(dtb)} md5={md5(dtb)}")
    print(f"     entries={len(ge)} real={len(greal)} raw={g_raw_size} padded={g_stored} slack={R.CAPACITY - g_stored}")
    for name, (raw, ino, data) in replaced.items():
        print(f"     replaced {name}: {by[name].size} -> {len(data)} B sha256={sha(data)} ino={ino}")
    print(f"     embedded readback {KO_X_NAME}: {len(emb_x)} B sha256={sha(emb_x)} matches_input={emb_x == ko_x}")
    print(f"     embedded readback {KO_L_NAME}: {len(emb_l)} B sha256={sha(emb_l)} matches_input={emb_l == ko_l}")
    print(f"     embedded readback {MODS_NAME}: {len(emb_m)} B sha256={sha(emb_m)} matches_input={emb_m == mods_data}")
    return out, dtb


def main():
    for name, want in EXPECT.items():
        p = HERE / name
        if not p.is_file() or sha(p.read_bytes()) != want:
            raise R.RepackError(f"earlier image changed/missing: {name}")
    if sha(BASE_ELF.read_bytes()) != BASE_ELF_SHA:
        raise R.RepackError("p190 base sha changed")
    if sha(BASE_DTB.read_bytes()) != BASE_DTB_SHA:
        raise R.RepackError("p190 dtb sha changed")
    if sha(LPORT_KO.read_bytes()) != LPORT_SHA:
        raise R.RepackError("p191 lport ko sha changed")
    if not XRDP_KO.is_file():
        raise R.RepackError(f"missing {XRDP_KO}")
    if sha(XRDP_KO.read_bytes()) != XRDP_SHA:
        raise R.RepackError(f"p194 xrdp ko sha changed: {sha(XRDP_KO.read_bytes())}")
    build_one("p194", "p194_overlay", HERE / "k618p194.elf", HERE / "k618p194.dtb")
    build_one("p194m", "p194m_overlay", HERE / "k618p194m.elf", HERE / "k618p194m.dtb")


if __name__ == "__main__":
    try:
        main()
    except R.RepackError as e:
        print(f"ERROR: {e}", file=sys.stderr)
        sys.exit(1)
