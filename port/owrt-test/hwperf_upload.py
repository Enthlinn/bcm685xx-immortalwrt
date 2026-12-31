#!/usr/bin/env python3
import os,time,sys
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
def send_chunk(b):
    tmp=IN+'.tmp'
    with open(tmp,'wb') as f: f.write(b)
    os.replace(tmp,IN)
    t=time.time()
    while os.path.exists(IN) and time.time()-t<1.0: time.sleep(0.02)
    time.sleep(0.06)
def send_str(s):
    b=s.encode()
    for i in range(0,len(b),48): send_chunk(b[i:i+48])
pos=os.path.getsize(LOG) if os.path.exists(LOG) else 0
script=open('port/owrt-test/hwperf_sampler.sh').read().replace('\r\n','\n')
send_str('\r'); time.sleep(0.2)
send_str("cat > /tmp/hwperf_sampler.sh <<'EOF_HW'\r")
for ln in script.splitlines(): send_str(ln+'\r')
send_str('EOF_HW\r'); time.sleep(0.2)
marker='UPHW_%d'%os.getpid()
send_str('echo '+marker+'\r')
time.sleep(0.2)
send_str("sh -n /tmp/hwperf_sampler.sh; echo SYN_RC=$?; wc -c /tmp/hwperf_sampler.sh\r")
t0=time.time(); buf=b''
while time.time()-t0<12:
    time.sleep(0.2)
    with open(LOG,'rb') as f: f.seek(pos); buf=f.read()
    if b'SYN_RC=' in buf and marker.encode() in buf:
        time.sleep(0.4); break
print(buf.decode('utf-8','replace')[-600:])
