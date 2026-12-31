#!/usr/bin/env python3
import os,sys,time,subprocess,threading
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
HAP='/home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py'
OUTDIR='/home/enthlinn/BGW320/port/owrt-test/logs'
tag=sys.argv[1] if len(sys.argv)>1 else 'p118'
dtb=sys.argv[2] if len(sys.argv)>2 else 'k618p116.dtb'
elf=sys.argv[3] if len(sys.argv)>3 else 'k618p116.elf'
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
def send(b):
    with open(IN,'wb') as f: f.write(b)
def seen(s):
    return s in bytes(buf)
subprocess.run(['python3',HAP,'off'],check=False)
time.sleep(2.0)
res={}
t2=threading.Thread(target=lambda: res.setdefault('on', subprocess.run(['python3',HAP,'on'],capture_output=True,text=True).stdout))
t2.start()
time.sleep(0.1)
deadline=time.time()+35; got_cfe=False
while time.time()<deadline:
    send(b'\r'); time.sleep(0.12)
    if seen(b'CFE>'): got_cfe=True; break
print('got_cfe',got_cfe,flush=True)
time.sleep(0.5)
def cmd(c,w):
    send(c+b'\r'); time.sleep(w); print(c.decode(errors='replace'),flush=True)
if got_cfe:
    cmd(b'',0.8); cmd(b'set_port 1',1.5)
    cmd(('ldt 192.168.1.100:'+dtb).encode(),1.5)
    cmd(('r 192.168.1.100:'+elf).encode(),1.5)
bd=time.time()+100; booted=False; panic=False
while time.time()<bd:
    time.sleep(2)
    if seen(b'Kernel panic'): panic=True; break
    if seen(b'root@ImmortalWrt'): booted=True; break
print('booted',booted,'panic',panic,'ha_on_done',not t2.is_alive(),flush=True)
t2.join(timeout=1)
time.sleep(1.0); stop=True; t.join(timeout=2)
d=bytes(buf)
open(os.path.join(OUTDIR,'board-'+tag+'.log'),'wb').write(d)
print('saved',len(d),flush=True)
print(d[-1200:].decode('utf-8','replace').replace('\r',''),flush=True)