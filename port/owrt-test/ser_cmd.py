#!/usr/bin/env python3
# Usage: python3 ser_cmd.py <outfile-or-> <cmd> [timeout_s]
import os, sys, time
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
outfile=sys.argv[1]; cmd=sys.argv[2]; timeout=float(sys.argv[3]) if len(sys.argv)>3 else 20.0
def send_chunk(b):
    tmp=IN+'.tmp'
    with open(tmp,'wb') as f: f.write(b)
    os.replace(tmp,IN)
    t=time.time()
    while os.path.exists(IN) and time.time()-t<1.0: time.sleep(0.03)
    time.sleep(0.10)
def send_chunked(s):
    b=s.encode()
    for i in range(0,len(b),48): send_chunk(b[i:i+48])
pos=os.path.getsize(LOG) if os.path.exists(LOG) else 0
send_chunked('\r'); time.sleep(0.2)
send_chunked(cmd+'\r')
marker=('ZZEND'+str(os.getpid())).encode()
send_chunked('echo ZZEND'+str(os.getpid())+'\r')
t0=time.time(); buf=b''
while time.time()-t0<timeout:
    time.sleep(0.15)
    try:
        with open(LOG,'rb') as f:
            f.seek(pos); buf=f.read()
    except FileNotFoundError: pass
    if marker in buf: break
text=buf.decode('utf-8','replace')
if outfile!='-':
    with open(outfile,'w') as f: f.write(text)
print(text[-6000:])
print('[ser_cmd] bytes=%d dt=%.1f'%(len(buf),time.time()-t0))
sys.exit(0 if marker in buf else 1)
