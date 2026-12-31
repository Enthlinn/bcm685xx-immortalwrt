#!/usr/bin/env python3
"""p187 (m8l1w1 C phase) cold boot helper: archiver + p125_boot.py + wait for shell prompt."""
import os, sys, time, threading, subprocess

SER = '/mnt/c/temp/serial.log'
IN = '/mnt/c/temp/serial.in'
ARC = '/tmp/serial_p187.log'
TAG = 'p187'
DTB = 'k618p187.dtb'
ELF = 'k618p187.elf'
t0 = time.time()
stop = False

def archiver():
    f = None; ino = None; pos = 0
    while not stop:
        try:
            if f is None:
                f = open(SER, 'rb'); st = os.fstat(f.fileno()); pos = st.st_size; ino = st.st_ino
            st = os.stat(SER)
            if st.st_ino != ino or st.st_size < pos:
                try:
                    f.seek(pos); d = f.read()
                except Exception:
                    d = b''
                if d:
                    with open(ARC, 'ab') as o: o.write(d)
                f.close(); f = open(SER, 'rb'); pos = 0; ino = os.fstat(f.fileno()).st_ino
            f.seek(pos); d = f.read()
            if d:
                with open(ARC, 'ab') as o: o.write(d)
                pos += len(d)
        except Exception:
            pass
        time.sleep(0.1)

open(ARC, 'wb').close()
th = threading.Thread(target=archiver, daemon=True); th.start()
time.sleep(0.4)

env = dict(os.environ, TAG=TAG, DTB=DTB, ELF=ELF)
out = open('/tmp/p187_boot.out', 'wb')
p = subprocess.Popen(['python3', '-u', 'p125_boot.py'], cwd='/home/enthlinn/BGW320/port/owrt-test',
                     env=env, stdout=out, stderr=subprocess.STDOUT)
while p.poll() is None and time.time() - t0 < 300:
    time.sleep(2)
out.close()
print('p125_boot rc=', p.poll(), 'elapsed=%.1f' % (time.time() - t0), flush=True)

def send(b):
    with open(IN + '.tmp', 'wb') as f: f.write(b)
    os.replace(IN + '.tmp', IN)

def tail(n=4000):
    try:
        sz = os.path.getsize(ARC)
        with open(ARC, 'rb') as f:
            f.seek(max(0, sz - n)); return f.read()
    except Exception:
        return b''

# wait for kernel boot + prompt
dl = time.time() + 100
last_poke = 0
while time.time() < dl:
    t = tail()
    if b'root@ImmortalWrt' in t and (t.rstrip().endswith(b'#') or t.rstrip().endswith(b'~#')):
        break
    if time.time() - last_poke > 2.0:
        send(b'\r'); last_poke = time.time()
    time.sleep(0.3)
print('PROMPT_WAIT elapsed=%.1f tail=' % (time.time() - t0), repr(tail(300)), flush=True)
time.sleep(2.0)
send(b'\r')
time.sleep(1.5)
print(tail(2000).decode('utf-8', 'replace'), flush=True)
stop = True
