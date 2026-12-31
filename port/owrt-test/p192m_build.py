#!/usr/bin/env python3
"""p192m_build.py -- BGW320-505 M8 p192m (all-port netdev overlay variant).

p192m = base k618p190.elf + p192 xrdp_m3_probe.ko + p191 bcm_lport_phys.ko
        + modified etc/modules.d/60-xrdp-m3 from p192m_overlay:
          stage=3 enable_writes=1 lport_ports=0x1f nd_lport_mask=0x1f
          phy_init=0 phy_poll=0 link_cfg=1 netdev_mode=1 diag=0
DTB   = k618p190.dtb (sha256 910816d4...29c5) copied to k618p192m.dtb.

The only binary difference vs p192 is the 12-byte-longer 60-xrdp-m3 overlay
entry (same xrdp/lport ko, same 02_network, all other cpio entries raw
identical). p192 artifacts are never modified. Refuses to overwrite existing
k618p192m.elf/.dtb. Does not touch M9, board, serial or TFTP.
"""
import hashlib
import os
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import repack_m3 as R  # noqa: E402

TAG = "p192m"
XRDP_KO = HERE.parent / "xrdp" / "xrdp_m3_probe.p192.ko"
LPORT_KO = HERE / "bcm_lport_phys.p191.ko"
KO_X_NAME = "lib/modules/6.18.69/xrdp_m3_probe.ko"
KO_L_NAME = "lib/modules/6.18.69/bcm_lport_phys.ko"
MODS_NAME = "etc/modules.d/60-xrdp-m3"
NET_NAME = "etc/board.d/02_network"
OVERLAY = HERE / "p192m_overlay"
BASE_ELF = HERE / "k618p190.elf"
BASE_ELF_SHA = "9ebb17358d7ab3338b52a0eae065561bd59a1696c499628b3519cedbd960a66f"
BASE_DTB = HERE / "k618p190.dtb"
BASE_DTB_SHA = "910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5"
OUT_ELF = HERE / "k618p192m.elf"
OUT_DTB = HERE / "k618p192m.dtb"
XRDP_SHA = "d02b4467a74a215bd118150b683c31503bac8b0fc4098abccedf89e7ac4f2767"
LPORT_SHA = "ab17a5c4b8701a276072c271fda3a61b740975ba6512d23928f67cb21c55ba4a"
P192_ELF_SHA = "70f7f1df717789a0eb79721e59f288492fd2075d678619f89af08d071212a360"
P192_DTB_SHA = BASE_DTB_SHA
P192_MD5 = "431491b390d7bada198f4aea35ad4b38"
MODS_EXPECT = "5d2d839b30f1d9863495253739a76e1580fada341de0ff443a0669d61f262b0c"
NET_SHA = "8f4acca58626d032bcbf678fd2f07b60fb758535365cba64d867ce5c68bbc631"
MODS_LINE = ("xrdp_m3_probe stage=3 enable_writes=1 lport_ports=0x1f "
             "nd_lport_mask=0x1f phy_init=0 phy_poll=0 link_cfg=1 "
             "netdev_mode=1 diag=0")

EXPECT = {
    "k618p187.elf": "4e59a08c71482c7ade885a33adc56d289a02e04a0508aaf8424647c4925ee64a",
    "k618p188.elf": "27951f4519244cc13eda06015bb6ac79609bc071ab115b1f2cc01abdba6ed63e",
    "k618p189.elf": "31c11b29ec55b04422427fabfc86feeca6a3015764dbe622b1987a473e1923b5",
    "k618p190.elf": BASE_ELF_SHA,
    "k618p190w.elf": "ead2e6ee606505233ced50ba4913744f5e38bfc5b4e864513ffb8035cf86e07c",
    "k618p190.dtb": BASE_DTB_SHA,
    "k618p191.elf": "057d3c523e7325ccd8a2252f93e919f0d20923d0b71629c1ba9a93a4fcb09525",
    "k618p191.dtb": BASE_DTB_SHA,
    "k618p192.elf": P192_ELF_SHA,
    "k618p192.dtb": P192_DTB_SHA,
    "bcm_lport_phys.p191.ko": LPORT_SHA,
    "p192_build.py": None,
}
KEY_KEEP = [
    NET_NAME,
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


def main():
    for name, want in EXPECT.items():
        if want is None:
            continue
        p = HERE / name
        if not p.is_file() or sha(p.read_bytes()) != want:
            raise R.RepackError(f"earlier image changed/missing: {name}")
    if not (HERE / "p192_build.py").is_file():
        raise R.RepackError("missing p192_build.py")
    if sha(BASE_ELF.read_bytes()) != BASE_ELF_SHA:
        raise R.RepackError("p190 base sha changed")
    if sha(BASE_DTB.read_bytes()) != BASE_DTB_SHA:
        raise R.RepackError("p190 dtb sha changed")
    if sha(XRDP_KO.read_bytes()) != XRDP_SHA:
        raise R.RepackError("p192 xrdp ko sha changed")
    if sha(LPORT_KO.read_bytes()) != LPORT_SHA:
        raise R.RepackError("p191 lport ko sha changed")
    if OUT_ELF.exists() or OUT_DTB.exists():
        raise R.RepackError(f"{TAG}: output exists, refusing to overwrite: {OUT_ELF}")
    if not (HERE / "k618p192.elf").is_file() or sha((HERE / "k618p192.elf").read_bytes()) != P192_ELF_SHA:
        raise R.RepackError("p192 elf missing/changed")
    if md5((HERE / "k618p192.elf").read_bytes()) != P192_MD5:
        raise R.RepackError("p192 elf md5 changed")
    if not (HERE / "p190_overlay" / MODS_NAME).is_file():
        raise R.RepackError("missing p190_overlay 60-xrdp-m3")
    mods_file = OVERLAY / MODS_NAME
    net_file = OVERLAY / NET_NAME
    if not mods_file.is_file() or not net_file.is_file():
        raise R.RepackError("p192m_overlay missing files")
    mods_data = mods_file.read_bytes()
    net_data = net_file.read_bytes()
    if sha(mods_data) != MODS_EXPECT or MODS_LINE not in mods_data.decode():
        raise R.RepackError("p192m_overlay 60-xrdp-m3 not as expected")
    if sha(net_data) != NET_SHA or net_data != (HERE / "p190_overlay" / NET_NAME).read_bytes():
        raise R.RepackError("p192m_overlay 02_network differs from p190_overlay")
    ko_x = XRDP_KO.read_bytes()
    ko_l = LPORT_KO.read_bytes()
    print(f"input xrdp ko : {XRDP_KO.name} {len(ko_x)} B sha256={sha(ko_x)}")
    print(f"input lport ko: {LPORT_KO.name} {len(ko_l)} B sha256={sha(ko_l)}")
    print(f"overlay 60-xrdp-m3: {len(mods_data)} B sha256={sha(mods_data)}")
    print(f"  line: {MODS_LINE}")
    print(f"overlay 02_network: {len(net_data)} B sha256={sha(net_data)} (raw retained)")

    base_prefix, base_payload = R.load_payload(BASE_ELF)
    entries, raw_end, raw_size, stored = R.inspect_archive(base_payload, str(BASE_ELF))
    real = [e for e in entries if e.name != R.TRAILER]
    by = {e.name: e for e in real}
    if base_payload[by[MODS_NAME].data_start:by[MODS_NAME].data_end] != (HERE / "p190_overlay" / MODS_NAME).read_bytes():
        raise R.RepackError("p190.elf 60-xrdp-m3 differs from p190_overlay")
    if base_payload[by[NET_NAME].data_start:by[NET_NAME].data_end] != net_data:
        raise R.RepackError("p190.elf 02_network differs from p192m_overlay")
    max_ino = max(e.fields[0] for e in real)
    now = int(HERE.stat().st_mtime)

    new_data = {KO_X_NAME: ko_x, KO_L_NAME: ko_l, MODS_NAME: mods_data}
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
        raise R.RepackError(f"{TAG}: archive too large")
    gap = R.SIZE_OFF - (R.CPIO_START + new_size)
    if gap < 0:
        raise R.RepackError(f"{TAG}: negative gap")
    payload = (base_payload[:R.CPIO_START] + new_archive +
               b"\x00" * (new_size - len(new_archive)) + b"\x00" * gap +
               new_size.to_bytes(R.SIZE_FIELD_LEN, "little") +
               base_payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:])
    if len(payload) != len(base_payload):
        raise R.RepackError(f"{TAG}: payload length changed")
    out = base_prefix + payload

    ge, g_raw_end, g_raw_size, g_stored = R.inspect_archive(payload, TAG)
    greal = [e for e in ge if e.name != R.TRAILER]
    gby = {e.name: e for e in greal}
    if len(ge) != len(entries) or len(greal) != len(real):
        raise R.RepackError(f"{TAG}: entry count changed")
    if g_stored != new_size or g_raw_size != len(new_archive):
        raise R.RepackError(f"{TAG}: size field mismatch")
    for e in real:
        if e.name in replaced:
            continue
        if gby[e.name].raw != e.raw or gby[e.name].fields != e.fields:
            raise R.RepackError(f"{TAG}: retained entry changed {e.name!r}")
        if e.name in KEY_KEEP and gby[e.name].raw != by[e.name].raw:
            raise R.RepackError(f"{TAG}: key overlay entry changed {e.name!r}")
    for name, (raw, ino, data) in replaced.items():
        g = gby[name]
        if g.raw != raw or g.size != len(data):
            raise R.RepackError(f"{TAG}: replaced raw/size mismatch {name!r}")
        if sha(payload[g.data_start:g.data_end]) != sha(data):
            raise R.RepackError(f"{TAG}: replaced content mismatch {name!r}")
    if payload[:R.CPIO_START] != base_payload[:R.CPIO_START] or \
       payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:] != base_payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:]:
        raise R.RepackError(f"{TAG}: pre/post payload changed")
    if payload[R.CPIO_START + new_size:R.SIZE_OFF] != b"\x00" * gap:
        raise R.RepackError(f"{TAG}: gap non-zero")

    dtb = BASE_DTB.read_bytes()
    if sha(dtb) != BASE_DTB_SHA:
        raise R.RepackError("dtb sha mismatch")
    atomic_write(OUT_ELF, out)
    atomic_write(OUT_DTB, dtb)
    if sha(OUT_ELF.read_bytes()) != sha(out) or sha(OUT_DTB.read_bytes()) != sha(dtb):
        raise R.RepackError(f"{TAG}: post-write sha mismatch")

    rp, rpl = R.load_payload(OUT_ELF)
    re_, _, _, _ = R.inspect_archive(rpl, str(OUT_ELF))
    re_real = [e for e in re_ if e.name != R.TRAILER]
    rby = {e.name: e for e in re_real}
    if rp != base_prefix or len(re_) != len(entries):
        raise R.RepackError(f"{TAG}: readback prefix/count mismatch")
    for e in real:
        if e.name not in replaced and rby[e.name].raw != e.raw:
            raise R.RepackError(f"{TAG}: readback retained entry changed {e.name!r}")
    emb_x = rpl[rby[KO_X_NAME].data_start:rby[KO_X_NAME].data_end]
    emb_l = rpl[rby[KO_L_NAME].data_start:rby[KO_L_NAME].data_end]
    emb_m = rpl[rby[MODS_NAME].data_start:rby[MODS_NAME].data_end]
    emb_n = rpl[rby[NET_NAME].data_start:rby[NET_NAME].data_end]
    if emb_x != ko_x or emb_l != ko_l or emb_m != mods_data or emb_n != net_data:
        raise R.RepackError(f"{TAG}: embedded readback mismatch")

    print(f"==== {TAG}: base={BASE_ELF.name} elf={OUT_ELF.name} ({len(out)} B) sha256={sha(out)} md5={md5(out)}")
    print(f"     dtb={OUT_DTB.name} ({len(dtb)} B) sha256={sha(dtb)} md5={md5(dtb)}")
    print(f"     entries={len(ge)} real={len(greal)} raw={g_raw_size} padded={g_stored} slack={R.CAPACITY - g_stored}")
    for name, (raw, ino, data) in replaced.items():
        print(f"     replaced {name}: {by[name].size} -> {len(data)} B sha256={sha(data)} ino={ino}")
    print(f"     embedded readback {KO_X_NAME}: {len(emb_x)} B sha256={sha(emb_x)} matches_input={emb_x == ko_x}")
    print(f"     embedded readback {KO_L_NAME}: {len(emb_l)} B sha256={sha(emb_l)} matches_input={emb_l == ko_l}")
    print(f"     embedded readback {MODS_NAME}: {len(emb_m)} B sha256={sha(emb_m)} matches_input={emb_m == mods_data}")
    print(f"     embedded readback {NET_NAME}: {len(emb_n)} B sha256={sha(emb_n)} matches_input={emb_n == net_data} (raw-identical to p190)")
    print("     60-xrdp-m3 xrdp lines:")
    for ln in emb_m.decode().splitlines():
        if "xrdp_m3_probe" in ln:
            print(f"       {ln.strip()}")
    print("     02_network lan/wan lines:")
    for ln in emb_n.decode().splitlines():
        if ("lan" in ln or "wan" in ln) and "ucidef_set_interface" in ln:
            print(f"       {ln.strip()}")

    # Cross-check: everything except the three replaced entries must be raw-identical to p192 payload.
    p2prefix, p2payload = R.load_payload(HERE / "k618p192.elf")
    p2e, _, _, _ = R.inspect_archive(p2payload, "p192")
    p2real = [e for e in p2e if e.name != R.TRAILER]
    p2by = {e.name: e for e in p2real}
    if len(p2by) != len(rby):
        raise R.RepackError("p192/p192m entry count differs")
    for e in p2real:
        if e.name in (KO_X_NAME, KO_L_NAME, MODS_NAME):
            continue
        if rby[e.name].raw != e.raw:
            raise R.RepackError(f"p192m differs from p192 unexpectedly in {e.name!r}")
    for nm in (KO_X_NAME, KO_L_NAME):
        p2d = p2payload[p2by[nm].data_start:p2by[nm].data_end]
        m2d = rpl[rby[nm].data_start:rby[nm].data_end]
        if m2d != p2d:
            raise R.RepackError(f"p192m module content differs from p192: {nm}")
    p2m = p2payload[p2by[MODS_NAME].data_start:p2by[MODS_NAME].data_end]
    m2m = rpl[rby[MODS_NAME].data_start:rby[MODS_NAME].data_end]
    if p2m == m2m:
        raise R.RepackError("p192m 60-xrdp-m3 equals p192")
    # p192/p192m archives differ only in the 60-xrdp-m3 entry and shifted inode/time fields;
    # count raw-identical entries explicitly.
    same = sum(1 for e in p2real if e.name not in (KO_X_NAME, KO_L_NAME, MODS_NAME) and rby[e.name].raw == e.raw)
    print(f"     vs p192: {same}/{len(p2real)} entries raw-identical (only {MODS_NAME} changed content; modules entries identical)")

    for name, want in EXPECT.items():
        if want is None:
            continue
        if sha((HERE / name).read_bytes()) != want:
            raise R.RepackError(f"earlier image changed after build: {name}")
    print("\np192m_build.py OK: k618p192m.elf/.dtb (p190 base and p192 artifacts untouched)")


if __name__ == "__main__":
    try:
        main()
    except R.RepackError as e:
        print(f"REFUSING: {e}", file=sys.stderr)
        sys.exit(1)
