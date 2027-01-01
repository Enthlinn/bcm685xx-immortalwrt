#!/usr/bin/env python3
"""
BGW320 M8 p217 build: base ELF = k618p216A.elf (p216 base output untouched).
Embeds p217 xrdp_m3_probe.ko (with e5_force_ic + TCAM IP_FLOW US/DS rule
support) plus etc/modules.d/60-xrdp-m3 into p216A's overlay layout.

p217o/f/u/d/p variants differ only in 60-xrdp-m3:
  p217 / p217o : baseline p216A + p217 defaults (e5_force_ic=0 e5_tcam_auto=0)
  p217f        : e5_force_ic=1, e5_tcam_auto=0
  p217u        : e5_force_ic=1 e5_tcam_auto=1 e5_tcam_table=5 (IP_FLOW_US)
  p217d        : e5_force_ic=1 e5_tcam_auto=1 e5_tcam_table=4 (IP_FLOW_DS)
  p217p        : e5_force_ic=1 e5_tcam_auto=1 table=5 forw_mode=0 (pkt)

DTB = k618p216A.dtb (sha256 910816d4...29c5) copied to k618p217*.dtb.
No other cpio entries change. Refuses overwrite; readback-verifies all.
"""
import hashlib, os, sys, tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import repack_m3 as R  # noqa: E402

KO_X_NAME = "lib/modules/6.18.69/xrdp_m3_probe.ko"
MODS_NAME = "etc/modules.d/60-xrdp-m3"
BASE_ELF = HERE / "k618p216A.elf"
BASE_DTB = HERE / "k618p216A.dtb"
BASE_ELF_SHA = "e6b4a2c669bce23d5135f99ac52afdf69b4292c0b9d4fb50f22cdd399b67ea16"
BASE_DTB_SHA = "910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5"
P216_KO = HERE.parent / "xrdp" / "xrdp_m3_probe.p216.ko"
P216_KO_SHA = "86f8aabf5071c8394503b1964d6886b792a27ced5ea5227552c3ba6824dd24a6"
P217_KO = HERE.parent / "xrdp" / "xrdp_m3_probe.p217.ko"
P217_KO_SHA = "abc3913d3a1aef1eda9286daee7b9c8dba871d072d28e3b6560c34da7dbbdab3"

JOBS = [
    ("p217",  HERE / "p217_overlay",  HERE / "k618p217.elf",  HERE / "k618p217.dtb"),
    ("p217o", HERE / "p217o_overlay", HERE / "k618p217o.elf", HERE / "k618p217o.dtb"),
    ("p217f", HERE / "p217f_overlay", HERE / "k618p217f.elf", HERE / "k618p217f.dtb"),
    ("p217u", HERE / "p217u_overlay", HERE / "k618p217u.elf", HERE / "k618p217u.dtb"),
    ("p217d", HERE / "p217d_overlay", HERE / "k618p217d.elf", HERE / "k618p217d.dtb"),
    ("p217p", HERE / "p217p_overlay", HERE / "k618p217p.elf", HERE / "k618p217p.dtb"),
]
EXPECT = {
    "k618p216A.elf": BASE_ELF_SHA,
    "k618p216A.dtb": BASE_DTB_SHA,
    "k618p190.elf": "9ebb17358d7ab3338b52a0eae065561bd59a1696c499628b3519cedbd960a66f",
    "../support/bcm_support_probe.p198.ko": "ff01d1094b7bf98931fefb77ebbd2381f7a9adf04eb602ecf42320f2dbba50db",
    "bcm_lport_phys.p191.ko": "ab17a5c4b8701a276072c271fda3a61b740975ba6512d23928f67cb21c55ba4a",
    "../xrdp/xrdp_m3_probe.p216.ko": P216_KO_SHA,
    "../xrdp/xrdp_m3_probe.p217.ko": P217_KO_SHA,
}
BASE_PARAMS = [
    b"lport_ports=0x13", b"nd_lport_mask=0x13", b"phy_init=1", b"netdev_mode=1",
    b"diag=0", b"pon_mode=ae10", b"arl_learn=1", b"arl_age_sec=300",
    b"bridge_iso_map=0x3f", b"def_flow_sel=0", b"m2_flow_sel_mask=0", b"ffc=1",
    b"tx_qos_map=1", b"e5_enable=1", b"e5_ttl=0",
    b"e5_l2_dst_mac=00:e0:1a:5c:24:a6", b"e5_l2_src_mac=20:78:52:c9:7d:3c",
    b"e5_phy_egress=0", b"e5_fwd_action=0", b"e5_qos_method=0",
    b"e5_l2_offset=18", b"e5_l2_tags=-1", b"def_flow_extra=0", b"e5_3tup=1",
    b"e5_redirect_mode=", b"e5_ssid=", b"e5_l2_hdr_size=14 ", b"e5_tx_flow=2 ",
    b"e5_to_lan=1 ", b"e5_actions=0 ", b"e5_fill_txf1=1 ", b"e5_queue=-1 ",
    b"def_flow_mode=1 ",
]
P217_PARAMS = [
    b"e5_force_ic=", b"e5_tcam_auto=", b"e5_tcam_table=", b"e5_tcam_action=",
    b"e5_tcam_to_lan=", b"e5_tcam_egress=", b"e5_tcam_tx_flow=",
    b"e5_tcam_queue=", b"e5_tcam_forw_mode=", b"e5_tcam_qos_method=",
    b"e5_tcam_prio=", b"e5_tcam_ct=", b"e5_tcam_match=",
    b"e5_tcam_include_mcast=", b"e5_tcam_etype=0x800", b"e5_tcam_l3proto=1",
    b"e5_tcam_src=192.168.1.171", b"e5_tcam_dst=10.0.0.2",
    b"e5_tcam_sport=12352", b"e5_tcam_dport=54332", b"e5_tcam_proto=17",
    b"e5_tcam_in_vport=1",
]
WANT = {
    "p217":  [b"e5_force_ic=0 ", b"e5_tcam_auto=0 "],
    "p217o": [b"e5_force_ic=0 ", b"e5_tcam_auto=0 "],
    "p217f": [b"e5_force_ic=1 ", b"e5_tcam_auto=0 "],
    "p217u": [b"e5_force_ic=1 ", b"e5_tcam_auto=1 ", b"e5_tcam_table=5 ",
              b"e5_tcam_forw_mode=1 ", b"e5_tcam_egress=2 ", b"e5_tcam_to_lan=1 ",
              b"e5_tcam_queue=161 ", b"e5_tcam_action=0 "],
    "p217d": [b"e5_force_ic=1 ", b"e5_tcam_auto=1 ", b"e5_tcam_table=4 ",
              b"e5_tcam_forw_mode=1 ", b"e5_tcam_egress=2 ", b"e5_tcam_to_lan=1 ",
              b"e5_tcam_queue=161 ", b"e5_tcam_action=0 "],
    "p217p": [b"e5_force_ic=1 ", b"e5_tcam_auto=1 ", b"e5_tcam_table=5 ",
              b"e5_tcam_forw_mode=0 ", b"e5_tcam_egress=2 ", b"e5_tcam_to_lan=1 ",
              b"e5_tcam_queue=161 ", b"e5_tcam_action=0 "],
}


def sha(b):
    return hashlib.sha256(b).hexdigest()


def atomic_write(path, data, mode=0o644):
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp = tempfile.mkstemp(prefix=path.name + ".", suffix=".tmp", dir=str(path.parent))
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data); f.flush(); os.fsync(f.fileno())
        os.chmod(tmp, mode); os.replace(tmp, path)
    except Exception:
        try: os.unlink(tmp)
        except OSError: pass
        raise


def build_one(tag, overlay_dir, out_elf, out_dtb,
              base_prefix, base_payload, entries, raw_end, raw_size, stored, by, real):
    mods_file = overlay_dir / MODS_NAME
    if not mods_file.is_file():
        raise R.RepackError(f"{tag}: {mods_file} missing")
    mods_data = mods_file.read_bytes()
    if b"pon_mode=ae10 pon_laser=1" not in mods_data or b"arl_learn=1" not in mods_data:
        raise R.RepackError(f"{tag}: overlay missing p201 stack/arl_learn params")
    for need in BASE_PARAMS + P217_PARAMS:
        if need not in mods_data:
            raise R.RepackError(f"{tag}: overlay missing {need.decode()}")
    for need in WANT[tag]:
        if need not in mods_data:
            raise R.RepackError(f"{tag}: variant params missing {need.decode()}")
    if out_elf.exists() or out_dtb.exists():
        raise R.RepackError(f"{tag}: output exists, refusing to overwrite: {out_elf}")

    ko_x = P217_KO.read_bytes()
    if sha(ko_x) != P217_KO_SHA:
        raise R.RepackError(f"{tag}: p217 ko sha mismatch")
    new_data = {MODS_NAME: mods_data, KO_X_NAME: ko_x}

    print(f"==== {tag}: overlay {overlay_dir.name}/{MODS_NAME} {len(mods_data)} B sha256={sha(mods_data)}")
    for ln in mods_data.decode().splitlines():
        if "xrdp_m3_probe" in ln:
            print(f"       {ln.strip()}")
    print(f"     input xrdp {P217_KO.name} {len(ko_x)} B sha256={sha(ko_x)}")

    max_ino = max(e.fields[0] for e in real)
    now = int(HERE.stat().st_mtime)
    replaced = {}
    nxt = max_ino + 1
    for name, data in new_data.items():
        e = by[name]
        fields = list(e.fields)
        fields[0] = nxt; nxt += 1; fields[5] = now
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
    atomic_write(out_elf, out); atomic_write(out_dtb, dtb)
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
    if got_ko != ko_x:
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
            raise R.RepackError(f"source/earlier image changed/missing: {name}")
    base_prefix, base_payload = R.load_payload(BASE_ELF)
    entries, raw_end, raw_size, stored = R.inspect_archive(base_payload, str(BASE_ELF))
    real = [e for e in entries if e.name != R.TRAILER]
    by = {e.name: e for e in real}
    base_mods = base_payload[by[MODS_NAME].data_start:by[MODS_NAME].data_end]
    if base_mods != (HERE / "p216A_overlay" / MODS_NAME).read_bytes():
        raise R.RepackError("base k618p216A.elf 60-xrdp-m3 differs from p216A_overlay")
    base_ko = base_payload[by[KO_X_NAME].data_start:by[KO_X_NAME].data_end]
    if sha(base_ko) != P216_KO_SHA:
        raise R.RepackError("base k618p216A.elf embedded xrdp ko differs from p216 ko")
    print(f"==== base {BASE_ELF.name}: {len(base_prefix) + len(base_payload)} B sha256={sha(BASE_ELF.read_bytes())}")
    print(f"     entries={len(entries)} real={len(real)} raw={raw_size} padded={stored} slack={R.CAPACITY - stored}")
    for tag, ov, out_elf, out_dtb in JOBS:
        build_one(tag, ov, out_elf, out_dtb,
                  base_prefix, base_payload, entries, raw_end, raw_size, stored, by, real)
    for name, want in EXPECT.items():
        if sha((HERE / name).resolve().read_bytes()) != want:
            raise R.RepackError(f"earlier image changed after build: {name}")
    print("\np217_build.py OK: k618p217{o,f,u,d,p} ELF+DTB (base k618p216A untouched)")


if __name__ == "__main__":
    try:
        sys.exit(main())
    except R.RepackError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)
