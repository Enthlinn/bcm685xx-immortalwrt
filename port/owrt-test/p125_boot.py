#!/usr/bin/env python3
import os,time,threading,subprocess,sys
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
HAP='/home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py'
TAG=os.environ.get('TAG','p125')
OUT=f'/home/enthlinn/BGW320/port/owrt-test/logs/board-{TAG}.log'
DTB=os.environ.get('DTB',f'k618{TAG}.dtb'); ELF=os.environ.get('ELF',f'k618{TAG}.elf')
IFINDEX=int(os.environ.get('IFINDEX','20'))
SET_PORT=os.environ.get('SET_PORT','1')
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
                f.close(); f=open(LOG,'rb'); pos=0; ino=os.fstat(f.fileno()).st_ino
            f.seek(pos); d=f.read()
            if d: buf.extend(d); pos+=len(d)
        except Exception: pass
        time.sleep(0.1)
    try:
        f.seek(pos); buf.extend(f.read()); f.close()
    except Exception: pass
t=threading.Thread(target=collector,daemon=True); t.start()
open(OUT,'wb').close()
def send(b):
    with open(IN+'.tmp','wb') as f: f.write(b)
    os.replace(IN+'.tmp',IN)
def dump(): open(OUT,'wb').write(bytes(buf))
ps=f"$r=Get-NetRoute -DestinationPrefix '192.168.1.254/32' -ErrorAction SilentlyContinue | Where-Object {{$_.InterfaceIndex -eq {IFINDEX}}}; if(-not $r){{ New-NetRoute -DestinationPrefix '192.168.1.254/32' -InterfaceIndex {IFINDEX} -NextHop 0.0.0.0 -RouteMetric 1 -PolicyStore ActiveStore | Out-Null; Write-Output 'ROUTE_ADDED'}} else {{ Write-Output 'ROUTE_OK' }}"
print(subprocess.run(['/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe','-NoProfile','-Command',ps],capture_output=True,text=True).stdout.strip(),flush=True)
print('power off 12s...',flush=True)
subprocess.run(['python3',HAP,'off'],check=False,capture_output=True)
time.sleep(12.0)
res={}
on=threading.Thread(target=lambda: res.setdefault('on', subprocess.run(['python3',HAP,'on'],capture_output=True,text=True).stdout))
on.start(); time.sleep(0.2)
cfe=False; last=0; dl=time.time()+420
while time.time()<dl:
    send(b'\r'); time.sleep(0.5)
    b=bytes(buf)
    if b'CFE>' in b[-40000:]: cfe=True; break
    if b'root@ImmortalWrt' in b[-40000:] or b'Kernel panic' in b[-40000:]: break
    if time.time()-last>30:
        last=time.time(); dump(); print('wait',round(last-t0),'len',len(b),'tail',repr(b[-80:]),flush=True)
print('cfe',cfe,'waited',round(time.time()-t0),'len',len(buf),flush=True)
if cfe:
    time.sleep(0.5); send(b'\r'); time.sleep(0.8)
    send(('set_port '+SET_PORT+'\r').encode()); time.sleep(1.5)
    for attempt in range(1,4):
        send(('ldt 192.168.1.100:'+DTB+'\r').encode()); time.sleep(4.0)
        if b'Finished loading' in bytes(buf)[-4000:] or b'loading 7' in bytes(buf)[-4000:]:
            break
        print('ldt attempt',attempt,'tail',repr(bytes(buf)[-200:]),flush=True)
    print('after ldt tail',bytes(buf)[-500:].decode('utf-8','replace').replace('\r',''),flush=True)
    if b'Finished loading' in bytes(buf)[-4000:] or b'CFE error' not in bytes(buf)[-4000:]:
        send(('r 192.168.1.100:'+ELF+'\r').encode()); time.sleep(1.5)
        dl=time.time()+145; booted=False; panic=False; last=0; last_enter=0.0
        while time.time()<dl:
            time.sleep(2); b=bytes(buf)
            if b'Kernel panic' in b[-40000:]: panic=True; break
            if b'root@ImmortalWrt' in b[-40000:] or b'cfg80211' in b[-8000:]: booted=True; break
            # OpenWrt prints "Please press Enter to activate this console" and
            # waits; send CR (throttled) and keep waiting for the shell prompt
            # instead of timing out as if the kernel never booted (p191).
            if b'Please press Enter' in b[-8000:] and time.time()-last_enter>3:
                send(b'\r'); last_enter=time.time()
                print('enter@',round(time.time()-t0),flush=True)
            if time.time()-last>20: last=time.time(); dump(); print('bootwait',round(last-t0),'len',len(b),flush=True)
        print('booted',booted,'panic',panic,flush=True)
time.sleep(1.5); stop=True; t.join(timeout=2); dump()
d=bytes(buf); print('saved',len(d),flush=True)
