#!/usr/bin/env python3
#!/usr/bin/env python3
"""
Base ELF = k618p213.elf (p213 p210+p211+rnr_dmem; base outputs untouched).
Same p216 ko embedded in all variants, differing only in etc/modules.d/60-xrdp-m3:
  p216A   baseline: p215 A stack + e5_queue=-1 e5_actions=0 def_flow_mode=1
  p216Q0c P216-1: p216A + e5_queue=0x10c (flow[24] u8 -> 0x0c; 0x10c only fw4 9-bit W0 hardcode at 0x278c)
  p216Q1  P216-1: p216A + e5_queue=1
  p216Q2  P216-1: p216A + e5_queue=2
  p216SPD P216-3: p216A + e5_actions=0x2000 (rdpa_fc_act_spdsvc bit13 -> ACTION_ID_SPDSVC bit3; tests 0x266c->0x2944)
  p216P   P216-3: p216A + def_flow_mode=0 (pkt/non-flow path into 0x278c)
All retained entries must stay raw-identical to base k618p213.elf.
DTB = k618p213.dtb (sha256 910816d4...29c5), copied to k618p216*.dtb.
Refuses to overwrite existing outputs; readback-verifies all replacements.
"""
import hashlib
import os
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import repack_m3 as R  # noqa: E402

KO_X_NAME = "lib/modules/6.18.69/xrdp_m3_probe.ko"
MODS_NAME = "etc/modules.d/60-xrdp-m3"
BASE_ELF = HERE / "k618p213.elf"
BASE_DTB = HERE / "k618p213.dtb"
BASE_ELF_SHA = "0de8816b291789c933ce3159f2f7ae7492fd656bfc0b0fe0ec277809dbe2feb5"
BASE_DTB_SHA = "910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5"
P209_KO = HERE.parent / "xrdp" / "xrdp_m3_probe.p209.ko"
P209_KO_SHA = "7b9aaa052ce1b05eb9f95bfd03fa00f0329ff9800c227d34f9af9fd750b20f7d"
P210_KO = HERE.parent / "xrdp" / "xrdp_m3_probe.p210.ko"
P210_KO_SHA = "f3afd7045397118cf18a76cf68bd7bb8855cd907cf1f593b20d61d874178128a"
P211_KO = HERE.parent / "xrdp" / "xrdp_m3_probe.p211.ko"
P211_KO_SHA = "8fa6098e9bc280aad08d34d279082f9788eae8ca672469178da6b4879d3c9bc9"
P213_KO = HERE.parent / "xrdp" / "xrdp_m3_probe.p213.ko"
P213_KO_SHA = "1186ce45fb7235b2fee4aba0aceb48d90759103d102b6fc300df49b30d2bb075"
P216_KO = HERE.parent / "xrdp" / "xrdp_m3_probe.p216.ko"
P216_KO_SHA = "86f8aabf5071c8394503b1964d6886b792a27ced5ea5227552c3ba6824dd24a6"

# (tag, overlay_dir, replace_xrdp, xrdp_ko_path, out_elf, out_dtb)
JOBS = [
    ("p216A", HERE / "p216A_overlay", True, P216_KO, HERE / "k618p216A.elf", HERE / "k618p216A.dtb"),
    ("p216Q0c", HERE / "p216Q0c_overlay", True, P216_KO, HERE / "k618p216Q0c.elf", HERE / "k618p216Q0c.dtb"),
    ("p216Q1", HERE / "p216Q1_overlay", True, P216_KO, HERE / "k618p216Q1.elf", HERE / "k618p216Q1.dtb"),
    ("p216Q2", HERE / "p216Q2_overlay", True, P216_KO, HERE / "k618p216Q2.elf", HERE / "k618p216Q2.dtb"),
    ("p216SPD", HERE / "p216SPD_overlay", True, P216_KO, HERE / "k618p216SPD.elf", HERE / "k618p216SPD.dtb"),
    ("p216P", HERE / "p216P_overlay", True, P216_KO, HERE / "k618p216P.elf", HERE / "k618p216P.dtb"),
]

EXPECT = {
    "k618p190.elf": "9ebb17358d7ab3338b52a0eae065561bd59a1696c499628b3519cedbd960a66f",
    "k618p190.dtb": BASE_DTB_SHA,
    "k618p206.elf": "a74149907e10338d2df71cc209215e74e4a794e7c59760b26a931c6604a8989f",
    "k618p206.dtb": BASE_DTB_SHA,
    "k618p211.elf": "fa89d51bcec47308747ddb7028f51a2b1edeee200495089e0b0f616037ca3067",
    "k618p211.dtb": BASE_DTB_SHA,
    "k618p213.elf": BASE_ELF_SHA,
    "k618p213.dtb": BASE_DTB_SHA,
    "../support/bcm_support_probe.p198.ko": "ff01d1094b7bf98931fefb77ebbd2381f7a9adf04eb602ecf42320f2dbba50db",
    "bcm_lport_phys.p191.ko": "ab17a5c4b8701a276072c271fda3a61b740975ba6512d23928f67cb21c55ba4a",
    "../xrdp/xrdp_m3_probe.p209.ko": P209_KO_SHA,
    "../xrdp/xrdp_m3_probe.p211.ko": P211_KO_SHA,
    "../xrdp/xrdp_m3_probe.p213.ko": P213_KO_SHA,
    "../xrdp/xrdp_m3_probe.p216.ko": P216_KO_SHA,
}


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


def build_one(tag, overlay_dir, replace_xrdp, ko_x_path, out_elf, out_dtb,
              base_prefix, base_payload, entries, raw_end, raw_size, stored, by, real):
    mods_file = overlay_dir / MODS_NAME
    if not mods_file.is_file():
        raise R.RepackError(f"{tag}: {mods_file} missing")
    mods_data = mods_file.read_bytes()
    if b"pon_mode=ae10 pon_laser=1" not in mods_data or b"arl_learn=1" not in mods_data:
        raise R.RepackError(f"{tag}: overlay missing p201 stack/arl_learn params")
    if tag.startswith("p216"):
        for need in (b"lport_ports=0x13", b"nd_lport_mask=0x13", b"phy_init=1",
                     b"netdev_mode=1", b"diag=0", b"pon_mode=ae10",
                     b"arl_learn=1", b"arl_age_sec=300", b"bridge_iso_map=0x3f",
                     b"def_flow_sel=0",
                     b"m2_flow_sel_mask=0", b"ffc=1", b"tx_qos_map=1",
                     b"e5_enable=1", b"e5_ttl=0",
                     b"e5_l2_dst_mac=00:e0:1a:5c:24:a6",
                     b"e5_l2_src_mac=20:78:52:c9:7d:3c",
                     b"e5_phy_egress=0", b"e5_fwd_action=0", b"e5_qos_method=0",
                     b"e5_l2_offset=18", b"e5_l2_tags=-1", b"def_flow_extra=0",
                     b"e5_3tup=1", b"e5_redirect_mode=", b"e5_ssid=",
                     b"e5_l2_hdr_size=", b"e5_tx_flow=", b"e5_to_lan=",
                     b"e5_actions=", b"e5_fill_txf1=", b"e5_queue=", b"def_flow_mode="):
            if need not in mods_data:
                raise R.RepackError(f"{tag}: overlay missing {need.decode()}")
        want = {
            "p216A": [b"e5_l2_hdr_size=14 ", b"e5_tx_flow=2 ", b"e5_to_lan=1 ",
                      b"e5_actions=0 ", b"e5_fill_txf1=1 ", b"e5_redirect_mode=-1 ",
                      b"e5_ssid=0 ", b"e5_queue=-1 ", b"def_flow_mode=1 "],
            "p216Q0c": [b"e5_l2_hdr_size=14 ", b"e5_tx_flow=2 ", b"e5_to_lan=1 ",
                        b"e5_actions=0 ", b"e5_fill_txf1=1 ", b"e5_queue=0x10c ",
                        b"e5_redirect_mode=-1 ", b"e5_ssid=0 ", b"def_flow_mode=1 "],
            "p216Q1": [b"e5_l2_hdr_size=14 ", b"e5_tx_flow=2 ", b"e5_to_lan=1 ",
                       b"e5_actions=0 ", b"e5_fill_txf1=1 ", b"e5_queue=1 ",
                       b"e5_redirect_mode=-1 ", b"e5_ssid=0 ", b"def_flow_mode=1 "],
            "p216Q2": [b"e5_l2_hdr_size=14 ", b"e5_tx_flow=2 ", b"e5_to_lan=1 ",
                       b"e5_actions=0 ", b"e5_fill_txf1=1 ", b"e5_queue=2 ",
                       b"e5_redirect_mode=-1 ", b"e5_ssid=0 ", b"def_flow_mode=1 "],
            "p216SPD": [b"e5_l2_hdr_size=14 ", b"e5_tx_flow=2 ", b"e5_to_lan=1 ",
                        b"e5_actions=0x2000 ", b"e5_fill_txf1=1 ", b"e5_queue=-1 ",
                        b"e5_redirect_mode=-1 ", b"e5_ssid=0 ", b"def_flow_mode=1 "],
            "p216P": [b"e5_l2_hdr_size=14 ", b"e5_tx_flow=2 ", b"e5_to_lan=1 ",
                      b"e5_actions=0 ", b"e5_fill_txf1=1 ", b"e5_queue=-1 ",
                      b"e5_redirect_mode=-1 ", b"e5_ssid=0 ", b"def_flow_mode=0 "],
        }[tag]
        for need in want:
            if need not in mods_data:
                raise R.RepackError(f"{tag}: variant params missing {need.decode()}")
    if out_elf.exists() or out_dtb.exists():
        raise R.RepackError(f"{tag}: output exists, refusing to overwrite: {out_elf}")

    new_data = {MODS_NAME: mods_data}
    if replace_xrdp:
        ko_x = ko_x_path.read_bytes()
        if sha(ko_x) != P216_KO_SHA:
            raise R.RepackError(f"{tag}: p216 ko sha mismatch")
        new_data[KO_X_NAME] = ko_x
    else:
        ko_x = None

    print(f"==== {tag}: overlay {overlay_dir.name}/{MODS_NAME} {len(mods_data)} B sha256={sha(mods_data)}")
    for ln in mods_data.decode().splitlines():
        if "xrdp_m3_probe" in ln:
            print(f"       {ln.strip()}")
    if replace_xrdp:
        print(f"     input xrdp {ko_x_path.name} {len(ko_x)} B sha256={sha(ko_x)}")

    max_ino = max(e.fields[0] for e in real)
    now = int(HERE.stat().st_mtime)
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
        raise R.RepackError("base dtb sha mismatch")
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
    if rpl[rby[MODS_NAME].data_start:rby[MODS_NAME].data_end] != mods_data:
        raise R.RepackError(f"{tag}: embedded 60-xrdp-m3 readback mismatch")
    got_ko = rpl[rby[KO_X_NAME].data_start:rby[KO_X_NAME].data_end]
    want_ko = ko_x if replace_xrdp else P209_KO.read_bytes()
    if got_ko != want_ko:
        raise R.RepackError(f"{tag}: embedded xrdp ko readback mismatch")
    board_net = rby["etc/board.d/02_network"]
    if rpl[board_net.data_start:board_net.data_end] != \
       (HERE / "p190_overlay" / "etc/board.d/02_network").read_bytes():
        raise R.RepackError(f"{tag}: 02_network differs from p190_overlay")

    print(f"     OUT {out_elf.name}: {len(out)} B md5={hashlib.md5(out).hexdigest()} sha256={sha(out)}")
    print(f"     OUT {out_dtb.name}: {len(dtb)} B md5={hashlib.md5(dtb).hexdigest()} sha256={sha(dtb)}")
    print(f"     entries={len(ge)} real={len(greal)} raw={g_raw_size} padded={g_stored} slack={R.CAPACITY - g_stored}")
    print(f"     replaced {MODS_NAME}: {by[MODS_NAME].size} -> {gby[MODS_NAME].size} sha256={sha(mods_data)}")
    print(f"     embedded {KO_X_NAME}: {len(got_ko)} B sha256={sha(got_ko)}")
    print(f"     raw/padded/slack: raw={g_raw_size} padded={g_stored} slack={R.CAPACITY - g_stored}")


def main():
    for name, want in EXPECT.items():
        p = (HERE / name).resolve()
        if not p.is_file() or sha(p.read_bytes()) != want:
            raise R.RepackError(f"earlier image/ko changed/missing: {name}")
    base_prefix, base_payload = R.load_payload(BASE_ELF)
    entries, raw_end, raw_size, stored = R.inspect_archive(base_payload, str(BASE_ELF))
    real = [e for e in entries if e.name != R.TRAILER]
    by = {e.name: e for e in real}
    base_mods = base_payload[by[MODS_NAME].data_start:by[MODS_NAME].data_end]
    if base_mods != (HERE / "p213_overlay" / MODS_NAME).read_bytes():
        raise R.RepackError("base k618p213.elf 60-xrdp-m3 differs from p213_overlay")
    base_ko = base_payload[by[KO_X_NAME].data_start:by[KO_X_NAME].data_end]
    if sha(base_ko) != P213_KO_SHA:
        raise R.RepackError("base k618p213.elf embedded xrdp ko differs from p213 ko")
    print(f"==== base {BASE_ELF.name}: {len(base_prefix) + len(base_payload)} B sha256={sha(BASE_ELF.read_bytes())}")
    print(f"     entries={len(entries)} real={len(real)} raw={raw_size} padded={stored} slack={R.CAPACITY - stored}")
    for tag, ov, replace_xrdp, ko_x_path, out_elf, out_dtb in JOBS:
        build_one(tag, ov, replace_xrdp, ko_x_path, out_elf, out_dtb,
                  base_prefix, base_payload, entries, raw_end, raw_size, stored, by, real)
    for name, want in EXPECT.items():
        if sha((HERE / name).resolve().read_bytes()) != want:
            raise R.RepackError(f"earlier image changed after build: {name}")
    print("\np216_build.py OK: k618p216{A,Q0c,Q1,Q2,SPD,P} ELF+DTB (base p213 untouched)")


if __name__ == "__main__":
    try:
        sys.exit(main())
    except R.RepackError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)
