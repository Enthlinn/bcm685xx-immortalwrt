#!/usr/bin/env python3
import os, time, threading, sys
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
BASE='/home/enthlinn/BGW320/port/owrt-test/logs'
TAG='p133'
OUT=f'{BASE}/{TAG}-exps23-console.txt'
buf=bytearray(); stop=False; lock=threading.Lock()
def collector():
    f=None; ino=None; pos=0
    while not stop:
        try:
            if f is None:
                f=open(LOG,'rb'); st=os.fstat(f.fileno()); pos=st.st_size; ino=st.st_ino
            st=os.stat(LOG)
            if st.st_ino!=ino or st.st_size<pos:
                try:
                    f.seek(pos); d=f.read()
                    if d:
                        with lock: buf.extend(d)
                except Exception: pass
                f.close(); f=open(LOG,'rb'); pos=0; ino=os.fstat(f.fileno()).st_ino
            f.seek(pos); d=f.read()
            if d:
                with lock: buf.extend(d)
                pos+=len(d)
                with open(OUT,'wb') as o: o.write(bytes(buf))
        except Exception: pass
        time.sleep(0.08)
def data():
    with lock: return bytes(buf)
def send_chunk(b):
    tmp=IN+'.tmp'
    with open(tmp,'wb') as f: f.write(b)
    os.replace(tmp,IN)
    t=time.time()
    while os.path.exists(IN) and time.time()-t<1.0: time.sleep(0.03)
    time.sleep(0.10)
def send_chunked(s):
    b=s.encode() if isinstance(s,str) else s
    for i in range(0,len(b),48): send_chunk(b[i:i+48])
def send_cmd(cmd, gap=0.15):
    send_chunked(cmd+'\r'); time.sleep(gap)
def wait_seen(needle, timeout, count=1, start=0):
    nb=needle if isinstance(needle,bytes) else needle.encode()
    t=time.time()
    while time.time()-t<timeout:
        if data().count(nb, start)>=count: return True
        time.sleep(0.15)
    return False
open(OUT,'wb').close()
th=threading.Thread(target=collector,daemon=True); th.start()
print('rescue start', time.strftime('%H:%M:%S'), flush=True)
# quiet sanity
send_chunk(b'\x03'); time.sleep(0.3)
send_cmd('echo RESCUE_START')
for mode,n in ((2,2),(3,3)):
    mb=f'EXP{n}_BEGIN'; md=f'EXP{n}_DUMP_BEGIN'; me=f'EXP{n}_DUMP_END'
    print('exp',n,'mode',mode,'BEGIN',time.strftime('%H:%M:%S'), flush=True)
    send_cmd(f'echo {mb}'); time.sleep(0.3)
    send_cmd('dmesg -c > /dev/null'); time.sleep(0.3)
    send_cmd(f'echo {mode} > /sys/module/xrdp_m3_probe/parameters/exp_run', gap=0.3)
    time.sleep(3.0)
    send_cmd('echo 1 > /sys/module/xrdp_m3_probe/parameters/diag_dump', gap=0.3)
    time.sleep(1.3)
    send_cmd(f'dmesg -c > /tmp/{TAG}_exp{n}.raw', gap=0.5)
    send_cmd(f'echo {md}'); time.sleep(0.3)
    send_cmd(f'cat /tmp/{TAG}_exp{n}.raw', gap=0.2)
    time.sleep(4.2)
    send_cmd(f'echo {me}', gap=0.3)
    ok=wait_seen(me, 8.0, count=2)
    print('exp',n,'mode',mode,'END seen',ok,time.strftime('%H:%M:%S'), flush=True)
    time.sleep(2.0)
time.sleep(1.0)
stop=True; th.join(timeout=2)
raw=bytes(buf)
open(OUT,'wb').write(raw)
print('saved bytes',len(raw),flush=True)
for n in (2,3):
    sb=raw.find(f'EXP{n}_BEGIN'.encode()); se=raw.rfind(f'EXP{n}_DUMP_END'.encode())
    if sb>=0 and se>sb:
        open(f'{BASE}/{TAG}-exp{n}.txt','wb').write(raw[sb:se+len(f'EXP{n}_DUMP_END')+1])
        print('saved exp%d'%n,se+len(f'EXP{n}_DUMP_END')+1-sb,flush=True)
# extract exp1 slice from prior console
p=open(f'{BASE}/{TAG}-insmod-console.txt','rb').read()
sb=p.find(b'EXP1_BEGIN'); se=p.rfind(b'EXP1_DUMP_END')
if sb>=0 and se>sb:
    open(f'{BASE}/{TAG}-exp1.txt','wb').write(p[sb:se+len(b'EXP1_DUMP_END')+1])
    print('saved exp1',se+len(b'EXP1_DUMP_END')+1-sb,flush=True)
print('DONE',flush=True)
