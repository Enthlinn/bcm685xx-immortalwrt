#!/usr/bin/env python3
"""Rebuild a BGW320-505 6.18 test initramfs by swapping in a new XRDP probe module.

Base image: port/owrt-test/k618p67xrdp2.elf (p65 kernel + xrdp_m2_probe.ko).
The script rewrites ONLY the cpio archive region:
  * unchanged cpio entries are copied byte-for-byte (their raw newc records);
  * the old xrdp probe module entry is replaced in place by the new .ko;
  * the archive is padded to a 512-byte boundary;
  * bytes from the archive end up to SIZE_OFF are zeroed;
  * uint64 __initramfs_size at SIZE_OFF is updated;
  * every byte from SIZE_OFF+8 to EOF (post-initramfs kernel sections, .data,
    rela/relr, etc.) is preserved verbatim.

Layout constants (verified against p65/p67):
  ELF load file offset 0x1000, payload starts at 0x1000;
  CPIO_START = 10576732 (payload offset of __initramfs_start);
  SIZE_OFF   = 42147168 (payload offset of __initramfs_size value);
  capacity   = SIZE_OFF - CPIO_START = 31570436 bytes.

The old archive was rebuilt from parsed entries; this script preserves raw
records of untouched entries instead. Replacing xrdp_m2_probe.ko with the same
bytes reproduces p67 bit-for-bit (same uppercase %08X newc headers).

Usage:
  python3 port/owrt-test/repack_m3.py port/xrdp/xrdp_m3_probe.ko
  python3 port/owrt-test/repack_m3.py port/xrdp/xrdp_m3_probe.ko -o port/owrt-test/k618p68xrdp.elf -f
  python3 port/owrt-test/repack_m3.py port/xrdp/xrdp_m3_probe.ko \
      --modules-d bcm_support_probe,bdmf_probe,bcm_lport_phys -o port/owrt-test/k618p70xrdp.elf -f
  python3 port/owrt-test/repack_m3.py --info
"""
from __future__ import annotations

import argparse
import datetime
import hashlib
import os
import re
import struct
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

WORKSPACE = Path("/home/enthlinn/BGW320")
DEFAULT_BASE = WORKSPACE / "port/owrt-test/k618p67xrdp2.elf"
DEFAULT_OUT = WORKSPACE / "port/owrt-test/k618p68xrdp.elf"

ELF_OFF = 0x1000
CPIO_START = 10576732
SIZE_OFF = 42147168
SIZE_FIELD_LEN = 8
CAPACITY = SIZE_OFF - CPIO_START
BOUNDARY = 512

MAGICS = (b"070701", b"070702")
TRAILER = "TRAILER!!!"
MODULES_D_ENTRY = "etc/modules.d/40-bcm6858-drivers"


class RepackError(Exception):
    pass


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def align4(n: int) -> int:
    return (n + 3) & ~3


def align512(n: int) -> int:
    return (n + BOUNDARY - 1) // BOUNDARY * BOUNDARY


def parse_modules_d(spec: str) -> bytes:
    """Turn a comma/whitespace separated module list into modules.d content."""
    names = [x for x in re.split(r"[\s,]+", spec.strip()) if x]
    if not names:
        raise RepackError("--modules-d list is empty")
    for name in names:
        if not re.fullmatch(r"[A-Za-z0-9_.-]+", name):
            raise RepackError(f"invalid module name in --modules-d: {name!r}")
    return ("\n".join(names) + "\n").encode("ascii")


@dataclass
class Entry:
    index: int
    name: str
    name_bytes: bytes
    fields: list[int]
    raw_start: int          # absolute payload offset
    raw_end: int
    data_start: int
    data_end: int
    raw: bytes

    @property
    def size(self) -> int:
        return self.fields[6]


def parse_cpio(payload: bytes, start: int = CPIO_START, end_limit: int | None = None) -> list[Entry]:
    """Parse a newc cpio archive, keeping each entry's exact raw record."""
    if end_limit is None:
        end_limit = len(payload)
    entries: list[Entry] = []
    p = start
    while True:
        if p + 110 > end_limit:
            raise RepackError(f"cpio header truncated at payload {p}")
        magic = payload[p:p + 6]
        if magic not in MAGICS:
            raise RepackError(f"bad cpio magic at payload {p}: {magic!r}")
        fields = [int(payload[p + 6 + i * 8:p + 6 + (i + 1) * 8], 16) for i in range(13)]
        filesize, namesize = fields[6], fields[11]
        if namesize < 1:
            raise RepackError(f"bad namesize {namesize} at payload {p}")
        name_end = p + 110 + namesize
        if name_end > end_limit:
            raise RepackError(f"entry name truncated at payload {p}")
        name_bytes = payload[p + 110:name_end - 1]
        try:
            name = name_bytes.decode("utf-8")
        except UnicodeDecodeError as exc:
            raise RepackError(f"non-utf8 cpio entry name at payload {p}") from exc
        data_start = align4(name_end)
        data_end = data_start + filesize
        raw_end = align4(data_end)
        if raw_end > end_limit:
            raise RepackError(
                f"entry {name!r} overruns limit: raw_end {raw_end} > {end_limit}"
            )
        entries.append(Entry(
            index=len(entries), name=name, name_bytes=name_bytes, fields=fields,
            raw_start=p, raw_end=raw_end, data_start=data_start, data_end=data_end,
            raw=payload[p:raw_end],
        ))
        p = raw_end
        if name == TRAILER:
            break
    if not entries or entries[-1].name != TRAILER:
        raise RepackError("cpio archive has no TRAILER!!!")
    return entries


def build_entry(name: str, data: bytes, template_fields: list[int] | None = None,
                ino: int = 0, mtime: int | None = None) -> bytes:
    name_bytes = name.encode("utf-8")
    if b"\x00" in name_bytes:
        raise RepackError("entry name contains NUL")
    if template_fields is not None:
        fields = list(template_fields)
    else:
        if mtime is None:
            mtime = int(datetime.datetime.now(datetime.timezone.utc).timestamp())
        fields = [ino, 0o100644, 0, 0, 1, mtime, 0, 0, 0, 0, 0, 0, 0]
    fields[6] = len(data)
    fields[11] = len(name_bytes) + 1
    header = b"070701" + b"".join(f"{v:08X}".encode("ascii") for v in fields)
    out = bytearray(header)
    out += name_bytes + b"\x00"
    out += b"\x00" * (align4(len(out)) - len(out))
    out += data
    out += b"\x00" * (align4(len(out)) - len(out))
    return bytes(out)


def load_payload(path: Path) -> tuple[bytes, bytes]:
    data = path.read_bytes()
    if len(data) < ELF_OFF or data[:4] != b"\x7fELF":
        raise RepackError(f"{path}: not an ELF image")
    payload = data[ELF_OFF:]
    if len(payload) <= SIZE_OFF + SIZE_FIELD_LEN:
        raise RepackError(f"{path}: payload too short ({len(payload)} bytes)")
    return data[:ELF_OFF], payload


def inspect_archive(payload: bytes, label: str) -> tuple[list[Entry], int, int, int]:
    """Return (entries, cpio_raw_end, cpio_raw_size, size_field)."""
    entries = parse_cpio(payload)
    raw_end = entries[-1].raw_end
    raw_size = raw_end - CPIO_START
    padded = align512(raw_size)
    if padded > CAPACITY:
        raise RepackError(
            f"{label}: archive padded size {padded} exceeds capacity {CAPACITY}"
        )
    stored = struct.unpack_from("<Q", payload, SIZE_OFF)[0]
    if stored != padded:
        raise RepackError(
            f"{label}: __initramfs_size field {stored} != computed padded size {padded}; "
            "base layout mismatch"
        )
    gap = payload[raw_end:SIZE_OFF]
    if any(gap):
        raise RepackError(f"{label}: nonzero bytes in gap after cpio trailer")
    return entries, raw_end, raw_size, stored


def resolve_remove_entries(entries: list[Entry], dest: str,
                           explicit: list[str] | None) -> list[Entry]:
    real = [e for e in entries if e.name != TRAILER]
    if explicit:
        by_name: dict[str, list[Entry]] = {}
        for e in real:
            by_name.setdefault(e.name, []).append(e)
        removed: list[Entry] = []
        for name in explicit:
            if name not in by_name:
                raise RepackError(f"--remove-entry not found in base archive: {name}")
            for e in by_name[name]:
                if e not in removed:
                    removed.append(e)
        return sorted(removed, key=lambda e: e.index)
    removed = []
    for e in real:
        base = e.name.rsplit("/", 1)[-1]
        if e.name == dest or (
            e.name.startswith("lib/modules/") and base.startswith("xrdp_")
            and base.endswith(".ko")
        ):
            removed.append(e)
    return removed


def verify_output(out_data: bytes, base_prefix: bytes, payload: bytes,
                  base_entries: list[Entry], removed: list[Entry], new_entry: Entry,
                  new_size: int, insert_pos: int,
                  changed_raw: dict[str, bytes] | None = None) -> None:
    if out_data[:ELF_OFF] != base_prefix:
        raise RepackError("verification failed: ELF header/prefix changed")
    if len(payload) != len(out_data) - ELF_OFF:
        raise RepackError("verification failed: payload length changed")
    stored = struct.unpack_from("<Q", payload, SIZE_OFF)[0]
    if stored != new_size:
        raise RepackError("verification failed: __initramfs_size not updated")
    out_entries = parse_cpio(payload)
    if CPIO_START + new_size > SIZE_OFF:
        raise RepackError("verification failed: archive overruns SIZE_OFF")
    if any(payload[out_entries[-1].raw_end:SIZE_OFF]):
        raise RepackError("verification failed: nonzero cpio padding/gap")
    if out_entries[-1].raw != base_entries[-1].raw:
        raise RepackError("verification failed: cpio trailer changed")
    removed_idx = {e.index for e in removed}
    kept_names = [e.name for e in base_entries if e.name != TRAILER and e.index not in removed_idx]
    expected_names = kept_names[:insert_pos] + [new_entry.name] + kept_names[insert_pos:]
    got_names = [e.name for e in out_entries if e.name != TRAILER]
    if got_names != expected_names:
        raise RepackError("verification failed: entry ordering/name mismatch")
    # Unchanged entries must be raw-identical records.
    changed_raw = changed_raw or {}
    base_by_name = {e.name: e for e in base_entries if e.name != TRAILER}
    for e in out_entries:
        if e.name == TRAILER or e.name == new_entry.name:
            continue
        if e.name in changed_raw:
            if e.raw != changed_raw[e.name]:
                raise RepackError(f"verification failed: replaced entry {e.name!r} mismatch")
            continue
        if e.name in base_by_name and e.raw != base_by_name[e.name].raw:
            raise RepackError(f"verification failed: entry {e.name!r} changed")
    # New module data and metadata must match.
    out_new = next(e for e in out_entries if e.name == new_entry.name)
    if out_new.raw != new_entry.raw:
        raise RepackError("verification failed: new entry record mismatch")
    if sha256_bytes(out_new.raw) != sha256_bytes(new_entry.raw):
        raise RepackError("verification failed: new entry hash mismatch")


def do_info(base: Path) -> int:
    prefix, payload = load_payload(base)
    entries, raw_end, raw_size, stored = inspect_archive(payload, str(base))
    real = [e for e in entries if e.name != TRAILER]
    print(f"base: {base}")
    print(f"base file sha256: {sha256_file(base)}")
    print(f"file size: {len(payload) + ELF_OFF}  payload size: {len(payload)}  ELF prefix: {len(prefix)}")
    print(f"CPIO_START={CPIO_START} SIZE_OFF={SIZE_OFF} CAPACITY={CAPACITY} max_padded={(CAPACITY // BOUNDARY) * BOUNDARY}")
    print(f"cpio entries: {len(entries)} (real {len(real)}), trailer raw_end={raw_end}")
    print(f"archive raw size: {raw_size}  padded/__initramfs_size: {stored}")
    print(f"slack (capacity - padded): {CAPACITY - stored} bytes")
    for e in real:
        base = e.name.rsplit("/", 1)[-1]
        if base.startswith("xrdp_") or e.name == "etc/modules.d/40-bcm6858-drivers":
            if "modules.d" in e.name:
                print(f"  {e.name}: size={e.size} content={payload[e.data_start:e.data_end]!r}")
            else:
                print(f"  {e.name}: size={e.size} mode={oct(e.fields[1])} ino={e.fields[0]} mtime={e.fields[5]} raw={e.raw_start}..{e.raw_end}")
    return 0


def do_repack(base: Path, ko: Path, out: Path, dest_entry: str | None,
              remove_entries: list[str] | None, force: bool,
              modules_d: str | None = None) -> int:
    if not ko.is_file():
        raise RepackError(f"ko not found: {ko}")
    base_prefix, base_payload = load_payload(base)
    base_entries, base_raw_end, base_raw_size, base_stored = inspect_archive(base_payload, str(base))
    ko_data = ko.read_bytes()
    if len(ko_data) < 4 or ko_data[:4] != b"\x7fELF":
        raise RepackError(f"{ko}: not an ELF .ko file")
    ko_hash = sha256_bytes(ko_data)
    ko_basename = ko.name
    dest = dest_entry or f"lib/modules/6.18.69/{ko_basename}"
    if not dest.startswith("/") and "/" not in dest:
        raise RepackError(f"destination entry must be a path: {dest}")

    removed = resolve_remove_entries(base_entries, dest, remove_entries)
    real = [e for e in base_entries if e.name != TRAILER]
    for e in real:
        if e.name == dest and e not in removed:
            removed.append(e)
    removed.sort(key=lambda e: e.index)
    if not removed:
        print("note: no existing xrdp module entry found; appending new entry before trailer", file=sys.stderr)
    dest_old = [e for e in removed if e.name == dest]
    template = dest_old[0] if dest_old else (removed[0] if removed else None)
    if template is not None:
        new_raw = build_entry(dest, ko_data, template_fields=template.fields)
        insert_at = template.index
    else:
        used_inos = {e.fields[0] for e in real}
        ino = max(used_inos) + 1 if used_inos else 1
        new_raw = build_entry(dest, ko_data, ino=ino)
        insert_at = len(real)

    changed_raw: dict[str, bytes] = {}
    modules_d_entry = None
    modules_d_content = None
    if modules_d is not None:
        modules_matches = [e for e in base_entries if e.name == MODULES_D_ENTRY]
        if len(modules_matches) != 1:
            raise RepackError(
                f"expected exactly one {MODULES_D_ENTRY} in base, found {len(modules_matches)}"
            )
        modules_d_entry = modules_matches[0]
        if modules_d_entry in removed:
            raise RepackError(
                f"--modules-d cannot be combined with removing {MODULES_D_ENTRY}"
            )
        modules_d_content = parse_modules_d(modules_d)
        modules_d_raw = build_entry(
            modules_d_entry.name, modules_d_content, template_fields=modules_d_entry.fields
        )
        changed_raw[modules_d_entry.name] = modules_d_raw

    removed_idx = {e.index for e in removed}
    new_parts: list[bytes] = []
    inserted = False
    for e in real:
        if e.index in removed_idx:
            if template is not None and e.index == template.index:
                new_parts.append(new_raw)
                inserted = True
            continue
        if modules_d_entry is not None and e.index == modules_d_entry.index:
            new_parts.append(modules_d_raw)
            continue
        new_parts.append(e.raw)
    if not inserted:
        new_parts.append(new_raw)
    new_parts.append(base_entries[-1].raw)
    new_archive = b"".join(new_parts)
    new_size = align512(len(new_archive))
    if new_size > CAPACITY:
        max_module = len(ko_data) - (new_size - CAPACITY)
        raise RepackError(
            f"new cpio padded size {new_size} exceeds capacity {CAPACITY} "
            f"by {new_size - CAPACITY} bytes; module is {len(ko_data)} bytes, "
            f"needs to shrink by at least {new_size - CAPACITY} bytes (max module {max_module})"
        )
    gap_len = SIZE_OFF - (CPIO_START + new_size)
    if gap_len < 0:
        raise RepackError("internal error: negative gap")
    new_payload = bytearray()
    new_payload += base_payload[:CPIO_START]
    new_payload += new_archive
    new_payload += b"\x00" * (new_size - len(new_archive))
    new_payload += b"\x00" * gap_len
    new_payload += struct.pack("<Q", new_size)
    new_payload += base_payload[SIZE_OFF + SIZE_FIELD_LEN:]
    if len(new_payload) != len(base_payload):
        raise RepackError("internal error: payload length changed")
    out_data = base_prefix + bytes(new_payload)

    # Parse the rebuilt archive region back and verify.
    insert_pos = sum(1 for e in real if e.index not in removed_idx and e.index < insert_at)
    tmp_entry = Entry(index=0, name=dest, name_bytes=dest.encode(), fields=[], raw_start=0, raw_end=0, data_start=0, data_end=0, raw=new_raw)
    verify_output(out_data, base_prefix, bytes(new_payload), base_entries, removed, tmp_entry,
                  new_size, insert_pos, changed_raw)
    # Verify post-initramfs region verbatim.
    if bytes(new_payload)[SIZE_OFF + SIZE_FIELD_LEN:] != base_payload[SIZE_OFF + SIZE_FIELD_LEN:]:
        raise RepackError("verification failed: post-initramfs bytes changed")
    if bytes(new_payload)[:CPIO_START] != base_payload[:CPIO_START]:
        raise RepackError("verification failed: kernel prefix changed")

    if out.exists() and not force:
        raise RepackError(f"output exists (use --force to overwrite): {out}")
    out.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=out.name + ".", suffix=".tmp", dir=str(out.parent))
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(out_data)
        os.replace(tmp_name, out)
    except Exception:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise

    out_sha = sha256_bytes(out_data)
    print("== repack_m3.py OK ==")
    print(f"base: {base}")
    print(f"base sha256: {sha256_file(base)}")
    print(f"base archive: entries={len(base_entries)} raw={base_raw_size} padded={base_stored}")
    print(f"new module: {ko} size={len(ko_data)} sha256={ko_hash}")
    print(f"dest entry: {dest} (mode={oct(template.fields[1]) if template else '0o100644'})")
    if removed:
        for e in removed:
            print(f"removed entry: {e.name} size={e.size}")
    else:
        print("removed entry: none (appended before TRAILER!!!)")
    if modules_d_entry is not None:
        print(f"modules.d: {MODULES_D_ENTRY} size={modules_d_entry.size}->{len(modules_d_content)} "
              f"content={modules_d_content!r}")
    print(f"new archive: entries={len(base_entries) - len(removed) + 1} raw={len(new_archive)} padded={new_size}")
    print(f"capacity: {CAPACITY} used: {new_size} slack: {CAPACITY - new_size}")
    print(f"__initramfs_size: {base_stored} -> {new_size} (offset {SIZE_OFF})")
    print(f"output: {out} size={len(out_data)} sha256={out_sha}")
    print(f"post-initramfs preserved: {len(base_payload) - (SIZE_OFF + SIZE_FIELD_LEN)} bytes")
    print("verification: ELF prefix OK; cpio entries OK; post-initramfs bytes OK")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("ko", nargs="?", help="new probe .ko file")
    ap.add_argument("-b", "--base", type=Path, default=DEFAULT_BASE, help=f"base ELF (default: {DEFAULT_BASE})")
    ap.add_argument("-o", "--out", type=Path, default=DEFAULT_OUT, help=f"output ELF (default: {DEFAULT_OUT})")
    ap.add_argument("-d", "--dest-entry", help="cpio destination path (default: lib/modules/6.18.69/<ko basename>)")
    ap.add_argument("--remove-entry", action="append", help="exact base cpio entry to remove (repeatable)")
    ap.add_argument("--modules-d", metavar="A,B,C",
                    help="replace etc/modules.d/40-bcm6858-drivers with this comma/space separated module list")
    ap.add_argument("-f", "--force", action="store_true", help="overwrite existing output")
    ap.add_argument("--info", action="store_true", help="print base archive info and exit")
    args = ap.parse_args()
    try:
        if args.info:
            return do_info(args.base)
        if not args.ko:
            ap.error("ko is required unless --info is used")
        return do_repack(args.base, Path(args.ko), args.out, args.dest_entry,
                         args.remove_entry, args.force, args.modules_d)
    except RepackError as exc:
        print(f"repack_m3.py ERROR: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
