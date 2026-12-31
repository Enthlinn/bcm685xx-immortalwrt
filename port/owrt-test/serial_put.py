#!/usr/bin/env python3
import os, sys, time, hashlib
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
def read_from(pos):
    try:
        with open(LOG,'rb') as f: f.seek(pos); return f.read()
    except FileNotFoundError: return b''
def send(data):
    with open(IN,'wb') as f: f.write(data)
def wait_dewrapped(pos, needle, timeout=5.0):
    end=time.time()+timeout
    while time.time()<end:
        d=read_from(pos).replace(b'\r',b'').replace(b'\n',b'')
        if needle in d: return True
        time.sleep(0.02)
    return False
def main():
    src, dst = sys.argv[1], sys.argv[2]
    chunk = int(sys.argv[3]) if len(sys.argv) > 3 else 400
    data=open(src,'rb').read(); hx=data.hex()
    send(b'\r'); time.sleep(0.4)
    pos=os.path.getsize(LOG) if os.path.exists(LOG) else 0
    send(('rm -f /tmp/xfer.hex '+dst+'\r').encode()); time.sleep(0.4)
    n=0
    for i in range(0,len(hx),chunk):
        part=hx[i:i+chunk]
        cmd="echo '"+part+"' >> /tmp/xfer.hex\r"
        pos=os.path.getsize(LOG) if os.path.exists(LOG) else 0
        send(cmd.encode()); n+=1
        if not wait_dewrapped(pos, part[-24:].encode(), 5.0):
            print('timeout waiting echo chunk', n, 'at', i, file=sys.stderr); sys.exit(3)
        time.sleep(0.02)
    marker='__PUT_DONE_%d__' % os.getpid()
    awk = "awk '{for(i=1;i<=length($0);i+=2){v=index(\"0123456789abcdef\",substr($0,i,1))-1;v=v*16+index(\"0123456789abcdef\",substr($0,i+1,1))-1;printf \"%c\",v}}' /tmp/xfer.hex > "+dst+"; echo "+marker+"; sha256sum "+dst+"; wc -c "+dst+"\r"
    pos=os.path.getsize(LOG) if os.path.exists(LOG) else 0
    send(awk.encode())
    end=time.time()+60
    out=b''
    while time.time()<end:
        out=read_from(pos)
        if marker.encode() in out: break
        time.sleep(0.2)
    time.sleep(0.5)
    out=read_from(pos)
    sys.stdout.write(out.decode('utf-8','replace'))
    print('LOCAL_SHA256', hashlib.sha256(data).hexdigest(), 'SIZE', len(data), 'CHUNKS', n)
if __name__=='__main__': main()
