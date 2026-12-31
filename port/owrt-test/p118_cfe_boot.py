#!/usr/bin/env python3
import os,time,threading
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
OUT='/home/enthlinn/BGW320/port/owrt-test/logs/board-p118-boot.log'
buf=bytearray(); stop=False
def collector():
    global buf
    f=None; ino=None; pos=0
    while not stop:
        try:
            st=os.stat(LOG)
            if ino is None:
                f=open(LOG,'rb'); f.seek(st.st_size); pos=st.st_size; ino=st.st_ino
            elif st.st_ino!=ino or st.st_size<pos:
                try:
                    f.seek(pos); buf.extend(f.read())
                except Exception: pass
                f.close(); f=open(LOG,'rb'); ino=st.st_ino; pos=0
            f.seek(pos); d=f.read()
            if d: buf.extend(d); pos+=len(d)
        except Exception: pass
        time.sleep(0.1)
    if f:
        try:
            f.seek(pos); buf.extend(f.read())
        except Exception: pass
        f.close()
t=threading.Thread(target=collector,daemon=True); t.start()
open(OUT,'wb').close()
def send(b):
    with open(IN,'wb') as f: f.write(b)
def dump():
    open(OUT,'wb').write(bytes(buf))
t0=time.time(); cfe=False; last=0
dl=time.time()+330
while time.time()<dl:
    send(b'\r'); time.sleep(0.4)
    b=bytes(buf)
    if b'CFE>' in b: cfe=True; break
    if b'root@ImmortalWrt' in b or b'Kernel panic' in b: break
    if time.time()-last>30:
        last=time.time(); dump(); print('wait',round(last-t0),'len',len(b),'tail',b[-80:],flush=True)
print('cfe',cfe,'waited',round(time.time()-t0),'len',len(buf),flush=True)
if cfe:
    time.sleep(0.4); send(b'\r'); time.sleep(0.8)
    send(b'set_port 1\r'); time.sleep(1.5)
    send(b'ldt 192.168.1.100:k618p116.dtb\r'); time.sleep(2.0)
    send(b'r 192.168.1.100:k618p116.elf\r'); time.sleep(1.5)
    dl=time.time()+120; booted=False; panic=False
    while time.time()<dl:
        time.sleep(2); b=bytes(buf)
        if b'Kernel panic' in b: panic=True; break
        if b'root@ImmortalWrt' in b: booted=True; break
        if time.time()-last>30: last=time.time(); dump(); print('bootwait len',len(b),flush=True)
    print('booted',booted,'panic',panic,flush=True)
time.sleep(1.0); stop=True; t.join(timeout=2); dump()
d=bytes(buf); print('saved',len(d),flush=True)
print(d[-1200:].decode('utf-8','replace').replace('\r',''),flush=True)