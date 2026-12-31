#!/usr/bin/env python3
"""Append one .ko entry to an existing BGW320 XRDP initramfs ELF (no removals)."""
from __future__ import annotations
import argparse, os, struct, sys, tempfile
from pathlib import Path
import repack_m3 as R

def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument('base', type=Path)
    ap.add_argument('ko', type=Path)
    ap.add_argument('-o', '--out', type=Path, required=True)
    ap.add_argument('-d', '--dest-entry')
    ap.add_argument('-f', '--force', action='store_true')
    a = ap.parse_args()
    prefix, payload = R.load_payload(a.base)
    entries, raw_end, raw_size, stored = R.inspect_archive(payload, str(a.base))
    real = [e for e in entries if e.name != R.TRAILER]
    ko = a.ko.read_bytes()
    if ko[:4] != b'\x7fELF':
        raise R.RepackError(f'{a.ko}: not an ELF .ko')
    dest = a.dest_entry or f'lib/modules/6.18.69/{a.ko.name}'
    if any(e.name == dest for e in real):
        raise R.RepackError(f'entry already exists: {dest}')
    ino = max((e.fields[0] for e in real), default=0) + 1
    new_raw = R.build_entry(dest, ko, ino=ino)
    new_archive = b''.join(e.raw for e in real) + new_raw + entries[-1].raw
    new_size = R.align512(len(new_archive))
    if new_size > R.CAPACITY:
        raise R.RepackError(f'archive too large: {new_size} > {R.CAPACITY}')
    gap_len = R.SIZE_OFF - (R.CPIO_START + new_size)
    out_payload = bytearray()
    out_payload += payload[:R.CPIO_START]
    out_payload += new_archive + b'\x00' * (new_size - len(new_archive))
    out_payload += b'\x00' * gap_len
    out_payload += struct.pack('<Q', new_size)
    out_payload += payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:]
    out_data = prefix + bytes(out_payload)
    chk = R.parse_cpio(bytes(out_payload))
    got = next(e for e in chk if e.name == dest)
    if got.raw != new_raw or sha_hex(getattr(got, 'raw', b'')) != sha_hex(new_raw):
        raise R.RepackError('verification failed: new entry mismatch')
    if bytes(out_payload)[R.SIZE_OFF + R.SIZE_FIELD_LEN:] != payload[R.SIZE_OFF + R.SIZE_FIELD_LEN:]:
        raise R.RepackError('verification failed: post-initramfs changed')
    if a.out.exists() and not a.force:
        raise R.RepackError(f'output exists: {a.out}')
    fd, tmp = tempfile.mkstemp(dir=str(a.out.parent), prefix=a.out.name + '.', suffix='.tmp')
    try:
        with os.fdopen(fd, 'wb') as f:
            f.write(out_data)
        os.replace(tmp, a.out)
    except Exception:
        try: os.unlink(tmp)
        except OSError: pass
        raise
    print(f'append OK: {dest} size={len(ko)} sha256={R.sha256_bytes(ko)}')
    print(f'entries: {len(real)+1} archive padded={new_size} slack={R.CAPACITY-new_size}')
    print(f'output: {a.out} size={len(out_data)} sha256={R.sha256_bytes(out_data)}')
    return 0

def sha_hex(b: bytes) -> str:
    import hashlib
    return hashlib.sha256(b).hexdigest()

if __name__ == '__main__':
    try:
        raise SystemExit(main())
    except R.RepackError as e:
        print(f'repack_add.py ERROR: {e}', file=sys.stderr)
        raise SystemExit(2)