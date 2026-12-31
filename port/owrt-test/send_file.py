#!/usr/bin/env python3
"""Reliable serial file transfer: gzip + hex printf chunks with per-chunk echo ACK."""
import sys, time, zlib, hashlib, os
LOG = "/mnt/c/temp/serial.log"; IN = "/mnt/c/temp/serial.in"
local, remote = sys.argv[1], sys.argv[2]
raw = open(local, "rb").read()
co = zlib.compressobj(9, zlib.DEFLATED, 16 + 15)
gz = co.compress(raw) + co.flush()
chunks = [gz[i:i+100] for i in range(0, len(gz), 100)]
def esc(b):
    return "".join(chr(92) + "x%02x" % x for x in b)
def send(s):
    with open(IN, "wb") as f:
        f.write(s.encode())
def wait_for(marker, start, timeout=6.0):
    t0 = time.time()
    while time.time() - t0 < timeout:
        time.sleep(0.03)
        try:
            d = open(LOG, "rb").read()
        except FileNotFoundError:
            continue
        if marker in d[start:]:
            return True
    return False
pos = os.path.getsize(LOG)
send("\r"); time.sleep(0.5); pos = os.path.getsize(LOG)
cmds = ["rm -f %s %s.gz" % (remote, remote)]
cmds += ["printf '%s' >> %s.gz" % (esc(c), remote) for c in chunks]
cmds += ["ls -l %s.gz" % remote, "md5sum %s.gz" % remote, "gzip -d %s.gz" % remote, "ls -l %s" % remote, "md5sum %s" % remote]
ok = True
for i, cmd in enumerate(cmds):
    mk = "M%d" % i
    t0 = os.path.getsize(LOG)
    send(cmd + "; echo " + mk + "\r")
    if not wait_for(("\r\n" + mk + "\r\n").encode(), t0, timeout=8.0):
        print("TIMEOUT chunk", i); ok = False; break
    if i % 20 == 0: print("chunk", i, "/", len(cmds), flush=True)
print("raw", len(raw), "gz", len(gz), "chunks", len(chunks), "md5", hashlib.md5(raw).hexdigest(), "gz_md5", hashlib.md5(gz).hexdigest(), "ok", ok)
if ok:
    d = open(LOG, "rb").read()
    tail = d[t0:].decode("utf-8", "replace")
    sys.stdout.write(tail)
sys.exit(0 if ok else 2)