import os,time,sys,json,re
IN='/mnt/c/temp/serial.log'; OUT='/mnt/c/temp/serial.in'
LOG='/tmp/p187_console.log'
def send(b):
    if isinstance(b,str): b=b.encode()
    with open(OUT+'.tmp','wb') as f: f.write(b)
    os.replace(OUT+'.tmp',OUT)
def sh(cmd, wait=6.0, quiet=False, prompt=True):
    pos=os.path.getsize(IN)
    send(cmd+'\r')
    t0=time.time(); out=b''
    while time.time()-t0<wait:
        time.sleep(0.1)
        try:
            sz=os.path.getsize(IN)
            if sz<pos: pos=0
            with open(IN,'rb') as f:
                f.seek(pos); out=f.read()
        except FileNotFoundError: pass
        if prompt and out.rstrip().endswith(b'#') and len(out)>10: break
    s=out.decode('utf-8','replace').replace('\r','')
    with open(LOG,'a') as o: o.write('\n===== CMD: '+cmd+'\n'+s+'\n')
    if not quiet: print(s, end='' if s.endswith('\n') else '\n', flush=True)
    return s
if __name__=='__main__':
    for c in sys.argv[1:]:
        sh(c, 10.0)
