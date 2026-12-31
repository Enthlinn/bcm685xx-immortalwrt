#!/usr/bin/env python3
import os,sys,time,subprocess,threading,re
BASE='/home/enthlinn/BGW320'; LOGDIR=BASE+'/port/owrt-test/logs'
LOG='/mnt/c/temp/serial.log'
PS='/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe'
SCRIPT='C:\\temp\\m7-arp\\p117_spoof.ps1'
N=int(sys.argv[1]) if len(sys.argv)>1 else 24
tag=sys.argv[2] if len(sys.argv)>2 else 'spoof'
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
                except Exception as e: pass
                f.close(); f=open(LOG,'rb'); ino=st.st_ino; pos=0
            f.seek(pos); d=f.read()
            if d:
                buf.extend(d); pos+=len(d)
        except Exception as e:
            pass
        time.sleep(0.15)
    if f:
        try:
            f.seek(pos); buf.extend(f.read())
        except Exception: pass
        f.close()
t=threading.Thread(target=collector,daemon=True); t.start()
console=LOGDIR+'/p117-spoof-console-n%d.txt'%N
t0=time.time()
with open(console,'w') as out:
    rc=subprocess.call([PS,'-NoProfile','-ExecutionPolicy','Bypass','-File',SCRIPT,'-N',str(N),'-Tag',tag],stdout=out,stderr=subprocess.STDOUT)
print('ps rc',rc,'elapsed',round(time.time()-t0,1),flush=True)
time.sleep(1.5); stop=True; t.join(timeout=2)
ser=LOGDIR+'/board-p117-spoof-serial-n%d.txt'%N
open(ser,'wb').write(bytes(buf))
print('serial slice',len(buf),'->',ser,flush=True)
print('--- PS console ---')
txt=open(console,errors='replace').read().replace('\r','')
for ln in txt.splitlines():
    if ln.startswith('SPOOF_') or 'ERR' in ln: print(ln[:350])
print('--- serial key lines ---')
st=bytes(buf).decode('utf-8','replace').replace('\r','')
keys=[x for x in st.splitlines() if ('RX#' in x or 'stage=3 complete RX' in x or 'xrdp_m3: tx' in x or 'tx_test' in x or 'WARNING' in x)]
print('key_lines',len(keys))
for ln in keys[-40:]: print(ln[:300])