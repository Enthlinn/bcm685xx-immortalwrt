#!/usr/bin/env python3
import os,time,threading,subprocess,glob
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
HAP='/home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py'
OUT='/home/enthlinn/BGW320/port/owrt-test/logs/board-p119.log'
DTB=os.environ.get('DTB','k618p116.dtb'); ELF=os.environ.get('ELF','k618p116.elf')
buf=bytearray(); stop=False; t0=time.time()
def collector():
    f=None; ino=None; pos=0
    while not stop:
        try:
            if f is None:
                f=open(LOG,'rb'); st=os.fstat(f.fileno()); pos=st.st_size; ino=st.st_ino
            st=os.stat(LOG)
            if st.st_ino!=ino or st.st_size<pos:
                try:
                    f.seek(pos); buf.extend(f.read())
                except Exception: pass
                f.close(); f=open(LOG,'rb'); pos=0; ino=lo_inode(f)
            f.seek(pos); d=f.read()
            if d: buf.extend(d); pos+=len(d)
        except Exception: pass
        time.sleep(0.1)
    try:
        f.seek(pos); buf.extend(f.read()); f.close()
    except Exception: pass
def lo_inode(f):
    return os.fstat(f.fileno()).st_ino
t=threading.Thread(target=collector,daemon=True); t.start()
open(OUT,'wb').close()
def send(b):
    with open(IN+'.tmp','wb') as f: f.write(b)
    os.replace(IN+'.tmp',IN)
def dump(): open(OUT,'wb').write(bytes(buf))
print('power off...',flush=True)
subprocess.run(['python3',HAP,'off'],check=False,capture_output=True)
time.sleep(3.0)
res={}
on=threading.Thread(target=lambda: res.setdefault('on', subprocess.run(['python3',HAP,'on'],capture_output=True,text=True).stdout))
on.start(); time.sleep(0.2)
cfe=False; last=0
dl=time.time()+420
while time.time()<dl:
    send(b'\r'); time.sleep(0.5)
    b=bytes(buf)
    if b'CFE>' in b[-40000:]: cfe=True; break
    if b'root@ImmortalWrt' in b[-40000:] or b'Kernel panic' in b[-40000:]: break
    if time.time()-last>30:
        last=time.time(); dump(); print('wait',round(last-t0),'len',len(b),'tail',repr(b[-100:]),flush=True)
print('cfe',cfe,'waited',round(time.time()-t0),'len',len(buf),flush=True)
if cfe:
    time.sleep(0.5); send(b'\r'); time.sleep(0.8)
    send(b'set_port 1\r'); time.sleep(1.5)
    send(('ldt 192.168.1.100:'+DTB+'\r').encode()); time.sleep(2.0)
    send(('r 192.168.1.100:'+ELF+'\r').encode()); time.sleep(1.5)
    dl=time.time()+150; booted=False; panic=False; last=0
    while time.time()<dl:
        time.sleep(2); b=bytes(buf)
        if b'Kernel panic' in b[-40000:]: panic=True; break
        if b'root@ImmortalWrt' in b[-40000:]: booted=True; break
        if time.time()-last>20: last=time.time(); dump(); print('bootwait',round(last-t0),'len',len(b),flush=True)
    print('booted',booted,'panic',panic,flush=True)
time.sleep(1.5); stop=True; t.join(timeout=2); dump()
d=bytes(buf); print('saved',len(d),flush=True)
print(d[-1500:].decode('utf-8','replace').replace('\r',''),flush=True)