#!/usr/bin/env python3
import os, sys, time, subprocess, threading
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
HAP='/home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py'
OUTDIR='/home/enthlinn/BGW320/port/owrt-test/logs'
dtb=sys.argv[1] if len(sys.argv)>1 else 'k618p11.dtb'
elf=sys.argv[2] if len(sys.argv)>2 else 'k618p36.elf'
tag=sys.argv[3] if len(sys.argv)>3 else 'p36'
def read_new(pos):
    try:
        with open(LOG,'rb') as f:
            f.seek(pos); d=f.read()
        return d
    except FileNotFoundError:
        return b''
def send(b):
    with open(IN,'wb') as f: f.write(b)
pos=os.path.getsize(LOG)
print('pos',pos,flush=True)
subprocess.run(['python3',HAP,'off'],check=False)
time.sleep(2.0)
res={}
t=threading.Thread(target=lambda: res.setdefault('on', subprocess.run(['python3',HAP,'on'],capture_output=True,text=True).stdout))
t.start()
time.sleep(0.1)
deadline=time.time()+35
got_cfe=False
while time.time()<deadline:
    send(b'\r')
    time.sleep(0.12)
    if b'CFE>' in read_new(pos):
        got_cfe=True
        break
print('got_cfe',got_cfe,flush=True)
time.sleep(0.5)
def cmd(c, w):
    send(c+b'\r'); time.sleep(w)
    print(c.decode(errors='replace'),flush=True)
if got_cfe:
    cmd(b'',0.8)
    cmd(b'set_port 1',1.5)
    cmd(('ldt 192.168.1.100:'+dtb).encode(),1.5)
    cmd(('r 192.168.1.100:'+elf).encode(),1.5)
# wait for boot or panic
boot_deadline=time.time()+90
booted=False; panic=False
while time.time()<boot_deadline:
    time.sleep(2)
    d=read_new(pos)
    if b'Kernel panic' in d:
        panic=True; break
    if b'root@ImmortalWrt' in d:
        booted=True; break
print('booted',booted,'panic',panic,'ha_on_done',not t.is_alive(),flush=True)
t.join(timeout=1)
d=read_new(pos)
open(os.path.join(OUTDIR,'board-'+tag+'.log'),'wb').write(d)
print('saved',len(d),flush=True)
print(d[-2500:].decode('utf-8','replace'),flush=True)
