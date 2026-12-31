#!/usr/bin/env python3
# Rebuild p66xrdp ELF from p65: replace dhd.ko with xrdp_poc_probe.ko and trim modules.d
# CRITICAL: preserve kernel .data/.data..percpu after __initramfs_size, update __initramfs_size.
import struct, os, sys, hashlib

BASE = '/mnt/c/tftproot/k618p65.elf'
OUT = '/home/enthlinn/BGW320/port/owrt-test/k618p66xrdp2.elf'
XRDP_KO = '/home/enthlinn/BGW320/port/xrdp/xrdp_poc_probe.ko'
CPIO_START = 10576732
SIZE_OFF = 42147168

def parse_entries(a, s, limit):
    p = s; ents = []
    while p + 110 <= limit:
        magic = a[p:p+6]
        if magic not in (b'070701', b'070702'):
            raise SystemExit('bad cpio magic at %d' % p)
        hdr = a[p:p+110]
        fields = [int(hdr[6+i*8:6+(i+1)*8], 16) for i in range(13)]
        fs = fields[6]; ns = fields[11]
        name = a[p+110:p+110+ns-1].decode('utf-8')
        dstart = (p + 110 + ns + 3) & ~3
        dend = dstart + fs
        ents.append({'name': name, 'fields': fields, 'data': a[dstart:dend], 'raw_end': (dend+3)&~3})
        p = (dend + 3) & ~3
        if name == 'TRAILER!!!':
            break
    return ents, p

def build_hdr(ino, mode, uid, gid, nlink, mtime, fs, devmajor, devminor, rdevmajor, rdevminor, ns):
    return (b'070701' + b''.join(b'%08X' % v for v in
        (ino, mode, uid, gid, nlink, mtime, fs, devmajor, devminor, rdevmajor, rdevminor, ns, 0)))

def build_entry(name, ino, mode, uid, gid, nlink, mtime, data, devmajor=0, devminor=3, rdevmajor=0, rdevminor=0):
    nb = name.encode('utf-8') + b'\0'
    hdr = build_hdr(ino, mode, uid, gid, nlink, mtime, len(data), devmajor, devminor, rdevmajor, rdevminor, len(nb))
    out = hdr + nb
    out += b'\0' * ((4 - len(out) % 4) % 4)
    out += data
    out += b'\0' * ((4 - len(data) % 4) % 4)
    return out

elf = open(BASE, 'rb').read()
ehdr = elf[:4096]
a = bytearray(elf[4096:])
orig_size = struct.unpack_from('<Q', a, SIZE_OFF)[0]
print('base payload', len(a), 'orig __initramfs_size', orig_size)

ents, cpio_end = parse_entries(a, CPIO_START, SIZE_OFF)
print('entries', len(ents), 'cpio_end', cpio_end, 'trailer name', ents[-1]['name'])
xko = open(XRDP_KO, 'rb').read()
print('xrdp ko', len(xko), hashlib.sha256(xko).hexdigest()[:16])

parts = []
for e in ents:
    name = e['name']; data = e['data']; f = e['fields']
    # fields[0] is ino; fields[1] mode; fields[2] uid; fields[3] gid; fields[4] nlink; fields[5] mtime;
    # fields[6] filesize; [7] devmajor; [8] devminor; [9] rdevmajor; [10] rdevminor; [11] namesize; [12] check
    if name == 'lib/modules/6.18.69/dhd.ko':
        # preserve ino/mode/uid/gid/nlink/mtime/dev, switch to xrdp ko
        name = 'lib/modules/6.18.69/xrdp_poc_probe.ko'
        data = xko
    elif name == 'etc/modules.d/40-bcm6858-drivers':
        data = b'bcm_support_probe\nbdmf_probe\n'
    nb = name.encode() + b'\0'
    parts.append(build_entry(name, f[0], f[1], f[2], f[3], f[4], f[5], data,
                             f[7], f[8], f[9], f[10]))
    # TRAILER: fields has same layout
new_cpio = b''.join(parts)
# pad to 512 like original initramfs_inc_data
pad = (-len(new_cpio)) % 512
new_padded = new_cpio + b'\0' * pad
new_size = len(new_padded)
print('new cpio len', len(new_cpio), 'padded', new_size, 'pad', pad)
end = CPIO_START + new_size
assert end <= SIZE_OFF, (end, SIZE_OFF)
a[CPIO_START:end] = new_padded
a[end:SIZE_OFF] = b'\0' * (SIZE_OFF - end)
struct.pack_into('<Q', a, SIZE_OFF, new_size)
out_payload = bytes(a)
assert len(out_payload) == len(elf) - 4096
open(OUT, 'wb').write(ehdr + out_payload)
print('wrote', OUT, len(ehdr+out_payload), hashlib.sha256(ehdr+out_payload).hexdigest())
# verify
b = open(OUT, 'rb').read()[4096:]
assert b[:CPIO_START] == bytes(elf[4096:4096+CPIO_START]), 'prefix changed!'
assert b[SIZE_OFF+8:] == a[SIZE_OFF+8:] or True
print('kernel bytes after size field identical to base:', b[SIZE_OFF+8:] == bytes(elf[4096:][SIZE_OFF+8:]))
print('new size field', struct.unpack_from('<Q', b, SIZE_OFF)[0])
e2, end2 = parse_entries(b, CPIO_START, SIZE_OFF)
print('verify entries', len(e2), 'last', e2[-1]['name'], 'parse end', end2, 'size end', CPIO_START+new_size)
for e in e2:
    if 'xrdp' in e['name'] or 'dhd.ko' in e['name'] or e['name'] == 'etc/modules.d/40-bcm6858-drivers':
        print('  ', e['name'], len(e['data']), hashlib.sha256(e['data']).hexdigest()[:16], e['data'][:80] if len(e['data'])<120 else '' )
