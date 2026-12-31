#!/usr/bin/env python3
# Usage: TAG=p142 python3 port/owrt-test/postcheck.py
import os, sys, time
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
BASE='/home/enthlinn/BGW320/port/owrt-test/logs'
TAG=os.environ.get('TAG','p142')
OUT=f'{BASE}/{TAG}-postcheck.txt'
CHUNK=48

def read_new(pos):
    try:
        with open(LOG,'rb') as f:
            f.seek(pos); return f.read()
    except FileNotFoundError:
        return b''

def send_chunk(b):
    tmp=IN+'.tmp'
    with open(tmp,'wb') as f: f.write(b)
    os.replace(tmp,IN)
    t=time.time()
    while os.path.exists(IN) and time.time()-t<1.0: time.sleep(0.03)
    time.sleep(0.10)

def send_chunked(s):
    b=s.encode()
    for i in range(0,len(b),CHUNK): send_chunk(b[i:i+CHUNK])

pos=os.path.getsize(LOG) if os.path.exists(LOG) else 0
send_chunked('\r')
time.sleep(0.3)
cmd='echo POST'+TAG+'; uptime; cat /proc/sys/kernel/printk; cat /sys/module/printk/parameters/ignore_loglevel; lsmod | grep -E "xrdp|bcm_lport|bcm_support|bdmf"; cat /proc/interrupts | grep -E "xrdp|36:|39:|40:|52:|53:|54:"; echo ZQ""ZQ71390901 RC=$?'
send_chunked(cmd+'\r')
marker=('ZQ'+'ZQ71390901').encode()
t0=time.time(); buf=b''
while time.time()-t0<15:
    time.sleep(0.2)
    buf=read_new(pos)
    if marker in buf: break
with open(OUT,'wb') as f: f.write(buf)
print(buf.decode('utf-8','replace'))
print('[postcheck] saved', OUT, 'bytes', len(buf), 'dt=%.1f'%(time.time()-t0))
sys.exit(0 if marker in buf else 1)
