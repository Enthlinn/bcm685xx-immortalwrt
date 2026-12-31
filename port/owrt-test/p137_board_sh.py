#!/usr/bin/env python3
import os,time,sys
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
def read_all():
    with open(LOG,'rb') as f: return f.read()
def send(b):
    with open(IN+'.tmp','wb') as f: f.write(b)
    os.replace(IN+'.tmp',IN)
    for _ in range(250):
        if not os.path.exists(IN): return True
        time.sleep(0.02)
    return False
def sh(cmd, timeout=20):
    tag='ZQ%08d'%int(time.time()*1000%100000000)
    pos=len(read_all())
    # echo line contains ZQ""tag; output prints ZQtag
    line=cmd+' ; echo ZQ""'+tag+' RC=$?'
    if not send((line+'\r').encode()): print('SENDTIMEOUT',flush=True)
    dl=time.time()+timeout; data=b''
    while time.time()<dl:
        time.sleep(0.12); data=read_all()[pos:]
        if ('ZQ'+tag).encode() in data:
            time.sleep(0.25); data=read_all()[pos:]; break
    return data.decode('utf-8','replace').replace('\r','')
if __name__=='__main__':
    print(sh(' '.join(sys.argv[1:]) if len(sys.argv)>1 else sys.stdin.read().strip()))