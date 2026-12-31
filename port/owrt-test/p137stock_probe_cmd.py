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
def run_cmd(sh, end_mark, wait=15):
    pos=len(read_all())
    if not send((sh+'\r').encode()):
        print('SENDTIMEOUT',end_mark,flush=True)
    dl=time.time()+wait; data=b''
    while time.time()<dl:
        time.sleep(0.12); data=read_all()[pos:]
        if end_mark.encode() in data:
            time.sleep(0.25); data=read_all()[pos:]; break
    else:
        pass
    return data.decode('utf-8','replace').replace('\r','')
if __name__=='__main__':
    cmds=sys.argv[1:]
    for i,cmd in enumerate(cmds):
        em='MARK_%02d_END'%i
        # command echo must not contain em; output prints em
        q=cmd.replace("'", "'\"'\"'")
        sh=("dmesg -c >/dev/null; /tmp/bdmfcli '%s' > /tmp/cli.out 2>&1; echo RC=$?; sleep 1; "
            "dmesg -c > /tmp/dm.raw; echo SZ$(wc -c < /tmp/cli.out)/$(wc -c < /tmp/dm.raw); "
            "cat /tmp/cli.out; head -n 60 /tmp/dm.raw; echo MAR\"K_%02d_END\"") % (q,i)
        txt=run_cmd(sh,em)
        print('### CMD %d: %s'%(i,cmd)); print(txt); print('### END %d'%i, flush=True)