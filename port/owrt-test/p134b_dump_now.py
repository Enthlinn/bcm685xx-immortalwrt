#!/usr/bin/env python3
import os,time,re,threading
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
BASE='/home/enthlinn/BGW320/port/owrt-test/logs'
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
        except Exception: pass
        time.sleep(0.05)
th=threading.Thread(target=collector,daemon=True); th.start()
def data():
    with lock: return bytes(buf)
def send_chunk(b):
    tmp=IN+'.tmp'
    with open(tmp,'wb') as f: f.write(b)
    os.replace(tmp,IN)
    t=time.time()
    while os.path.exists(IN) and time.time()-t<1.0: time.sleep(0.02)
    time.sleep(0.08)
def send_chunked(s):
    b=s.encode() if isinstance(s,str) else s
    for i in range(0,len(b),40): send_chunk(b[i:i+40])
def wait_for(n,to,start=0):
    nb=n.encode() if isinstance(n,str) else n; t0=time.time()
    while time.time()-t0<to:
        if nb in data()[start:]: return True,time.time()-t0
        time.sleep(0.1)
    return False,time.time()-t0
send_chunk(b'\r'); time.sleep(0.4)
# confirm active
i=len(data()); send_chunked("cat /sys/module/xrdp_m3_probe/parameters/rnr_trace_early_dump; echo P134''ACTIVE\r")
ok,dt=wait_for('P134ACTIVE',5,i); print('ACTIVE ok',ok,dt,repr(data()[i:i+300]))
# clear dmesg
i=len(data()); send_chunked("dmesg -c > /dev/null; echo P134''CLR\r")
ok,dt=wait_for('P134CLR',5,i); print('CLR ok',ok,dt)
# trigger early dump (synchronous)
i=len(data()); send_chunked("echo 1 > /sys/module/xrdp_m3_probe/parameters/rnr_trace_early_dump; echo P134''DUMPOK=$?\r")
t0=time.time(); ok,dt=wait_for('P134DUMPOK=',40,i); print('DUMPOK ok',ok,dt)
# save dmesg
i=len(data()); send_chunked("dmesg -c > /tmp/p134b_ed.raw; echo P134''EDSIZE=$(wc -c < /tmp/p134b_ed.raw)\r")
ok,dt=wait_for('P134EDSIZE=',6,i); print('EDSIZE ok',ok,dt,repr(data()[i:i+300]))
# cat dmesg
i=len(data()); send_chunked("echo P134''EB; cat /tmp/p134b_ed.raw; echo P134''EE\r")
ok,dt=wait_for('P134EE',15,i); print('CAT ok',ok,dt)
b=data()[i:]
a=b.find(b'P134EB'); z=b.rfind(b'P134EE')
dm=b[a+6:z] if a>=0 and z>a else b''
dm=dm.replace(b'\r',b'')
open(BASE+'/p134b-earlytrace-dmesg.txt','wb').write(dm)
open(BASE+'/p134b-earlytrace-console.txt','wb').write(bytes(buf))
print('saved dmesg bytes',len(dm),'console bytes',len(buf))
stop=True; th.join(timeout=2)