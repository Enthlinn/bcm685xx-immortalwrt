import os, time, subprocess, sys
IN='/mnt/c/temp/serial.log'; OUT='/mnt/c/temp/serial.in'
PS='/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe'
def send(b):
    with open(OUT+'.tmp','wb') as f: f.write(b)
    os.replace(OUT+'.tmp',OUT)
def sh(cmd, wait=8.0):
    pos=os.path.getsize(IN); send((cmd+'\r').encode()); t0=time.time(); out=b''
    while time.time()-t0<wait:
        time.sleep(0.1)
        sz=os.path.getsize(IN)
        if sz<pos: pos=0
        with open(IN,'rb') as f: f.seek(pos); out=f.read()
        if out.rstrip().endswith(b'#'): break
    return out.decode('utf-8','replace').replace('\r','')
def board_run(cmd, wait):
    pos=os.path.getsize(IN); send((cmd+'\r').encode()); t0=time.time(); out=b''
    while time.time()-t0<wait:
        time.sleep(0.25)
        sz=os.path.getsize(IN)
        if sz<pos: pos=0
        with open(IN,'rb') as f: f.seek(pos); out=f.read()
        t=out.decode('utf-8','replace')
        if t.rstrip().endswith('#') and '\nroot@ImmortalWrt:~#' in t: time.sleep(0.4); break
    return out.decode('utf-8','replace').replace('\r',''), time.time()-t0
def snap():
    return sh("grep -E 'xrdp_m3' /proc/interrupts; cat /proc/softirqs | head -12; cat /proc/net/dev | grep m3lan4")
def parse(s):
    irq=0; soft={}; dev=None
    for l in s.splitlines():
        if l.strip().startswith('36:'):
            irq=int(l.split()[1])
        for k in ('NET_RX','NET_TX','TASKLET','SCHED','HI','TIMER'):
            if l.strip().startswith(k+':'):
                soft[k]=int(l.split()[1])
        if l.startswith('m3lan4:'):
            f=l.split(':',1)[1].split(); dev=(int(f[0]),int(f[1]),int(f[2]),int(f[3]),int(f[8]),int(f[9]))
    return irq, soft, dev
secs=int(sys.argv[1]) if len(sys.argv)>1 else 15
port=sys.argv[2] if len(sys.argv)>2 else '9003'
a0=parse(snap())
w=subprocess.Popen([PS,'-NoProfile','-ExecutionPolicy','Bypass','-File','C:\\temp\\win_send.ps1','-Secs',str(secs),'-Port',port],stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
time.sleep(2.0)
out,el=board_run(f"sleep {secs} | nc 192.168.1.104 {port} > /dev/null; echo RXTEST_DONE", secs+40)
try: wout=w.communicate(timeout=20)[0].decode('gbk','replace')
except subprocess.TimeoutExpired: w.kill(); wout=w.communicate()[0].decode('gbk','replace')+'(TIMEOUT)'
a1=parse(snap())
print("WIN:", wout.strip(), "| board elapsed", round(el,1))
print("IRQ xrdp_m3_rx delta:", a1[0]-a0[0])
print("SOFT NET_RX delta:", a1[1].get('NET_RX',0)-a0[1].get('NET_RX',0), "SCHED:", a1[1].get('SCHED',0)-a0[1].get('SCHED',0))
print("DEV delta rx_bytes", a1[2][0]-a0[2][0], "rx_pkts", a1[2][1]-a0[2][1], "rx_err", a1[2][2]-a0[2][2], "rx_drop", a1[2][3]-a0[2][3])
