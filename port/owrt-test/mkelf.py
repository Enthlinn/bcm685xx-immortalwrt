#!/usr/bin/env python3
"""Wrap an OpenWrt initramfs-kernel.bin into the single-PT_LOAD CFE ELF layout."""
import struct, sys, os

def make_elf(bin_path, elf_path, entry=0x10000000):
    data = open(bin_path, 'rb').read()
    hdr = struct.pack('<16sHHIQQQIHHHHHH',
                      b'\x7fELF' + bytes([2,1,1,0]) + b'\0'*8,
                      2, 183, 1, entry, 64, 4096 + len(data), 0,
                      64, 56, 1, 0, 0, 0)
    ph = struct.pack('<IIQQQQQQ', 1, 7, 4096, entry, entry, len(data), len(data), 4096)
    with open(elf_path, 'wb') as f:
        f.write(hdr + ph + b'\0'*(4096 - len(hdr) - len(ph)))
        f.write(data)
    print(f'wrote {elf_path}: {4096+len(data)} bytes (payload {len(data)}, md5 {os.popen("md5sum "+elf_path).read().split()[0]})')

if __name__ == '__main__':
    if len(sys.argv) < 3:
        sys.exit('usage: mkelf.py <initramfs-kernel.bin> <out.elf> [entry_hex]')
    entry = int(sys.argv[3], 16) if len(sys.argv) > 3 else 0x10000000
    make_elf(sys.argv[1], sys.argv[2], entry)
