#!/usr/bin/env python3
import os, time, threading, subprocess, sys, glob
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
BASE='/home/enthlinn/BGW320/port/owrt-test/logs'
TAG=os.environ.get('TAG','p130')
MODE=os.environ.get('MODE','2')
ITERS=os.environ.get('CAP_ITERS','210')
CAP_WAIT=int(os.environ.get('CAP_WAIT','180'))
INSMOD_LOG=f'{BASE}/{TAG}-insmod-console.txt'
RUN_LOG=f'{BASE}/{TAG}-run-console.txt'
CAP_LOG=f'{BASE}/{TAG}-capture-console.txt'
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
                with open(INSMOD_LOG,'wb') as o: o.write(bytes(buf))
        except Exception: pass
        time.sleep(0.08)
def data():
    with lock: return bytes(buf)
def file_ready():
    return IN not in os.listdir('/mnt/c/temp') if os.path.exists('/mnt/c/temp') else True
def send_chunk(b):
    tmp=IN+'.tmp'
    with open(tmp,'wb') as f: f.write(b)
    os.replace(tmp,IN)
    t=time.time()
    while os.path.exists(IN) and time.time()-t<1.0: time.sleep(0.03)
    time.sleep(0.10)
def send_chunked(s):
    b=s.encode() if isinstance(s,str) else s
    for i in range(0,len(b),48): send_chunk(b[i:i+48])
def log(msg):
    with open(RUN_LOG,'a') as f: f.write(msg+'\n')
    print(msg,flush=True)
# init logs
open(INSMOD_LOG,'wb').close(); open(RUN_LOG,'w').close()
th=threading.Thread(target=collector,daemon=True); th.start()
params=('stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 dump_limit=16 max_pkts=64 '
 'diag=1 recycle_rings=1 feed_entries=16384 ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 '
 'diag_ms=2000 tx_port=1 tx_test=8 tx_gap_ms=500 tx_auto_reply=1 board_ip=192.168.1.77 host_ip=192.168.1.100 '
 'src_mac=20:78:52:c9:7d:3c def_flow=1 def_flow_action=2 link_cfg=0 tcam_trap=0 tcam_post_lport=1 '
 'context_cfg=1 phy_init=0 phy_poll=0 cpu_redirect_mode='+MODE)
# split params into short shell variables to stay below the board's ~510-char line limit
p1='stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 dump_limit=16 max_pkts=64 diag=1 recycle_rings=1'
p2='feed_entries=16384 ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 diag_ms=2000 tx_port=1 tx_test=8 tx_gap_ms=500'
p3='tx_auto_reply=1 board_ip=192.168.1.77 host_ip=192.168.1.100 src_mac=20:78:52:c9:7d:3c def_flow=1 def_flow_action=2 link_cfg=0'
p4='tcam_trap=0 tcam_post_lport=1 context_cfg=1 phy_init=0 phy_poll=0 cpu_redirect_mode='+MODE
cmd='(insmod /lib/modules/6.18.69/xrdp_m3_probe.ko $P1 $P2 $P3 $P4; echo $? > /tmp/'+TAG+'_rc) > /tmp/'+TAG+'_insmod.log 2>&1 &\r'
log('MODE='+MODE+' params='+params)
# start capture
ps=['/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe','-NoProfile','-ExecutionPolicy','Bypass','-File','C:\\temp\\m7-arp\\p130_capture.ps1','-CompId','0','-Iterations',ITERS,'-SleepMs','120','-IcmpEvery','4','-Tag',TAG+'cap']
cf=open(CAP_LOG,'wb')
cap=subprocess.Popen(ps,stdout=cf,stderr=subprocess.STDOUT)
log('capture started pid='+str(cap.pid))
time.sleep(7.0)
pre=os.path.getsize(INSMOD_LOG) if os.path.exists(INSMOD_LOG) else 0
log('sending insmod at '+time.strftime('%H:%M:%S')+' serial bytes captured='+str(len(data())))
send_chunked("P1='"+p1+"'\r"); time.sleep(0.25)
send_chunked("P2='"+p2+"'\r"); time.sleep(0.25)
send_chunked("P3='"+p3+"'\r"); time.sleep(0.25)
send_chunked("P4='"+p4+"'\r"); time.sleep(0.35)
send_chunked(cmd)
t_start=time.time(); stage3=None; txdone=None; dl=time.time()+110
while time.time()<dl:
    time.sleep(0.5)
    s=data()
    if stage3 is None and b'stage3 complete' in s:
        stage3=time.time()-t_start; log('stage3 complete seen after %.1fs'%stage3)
    if txdone is None and b'tx_test: done' in s:
        txdone=time.time()-t_start; log('tx_test done seen after %.1fs'%txdone)
    if stage3 is not None and txdone is not None and (time.time()-t_start)>max(stage3,txdone)+8:
        break
    if stage3 is not None and (time.time()-t_start)>max(stage3,4)+18:
        break
log('stage3=%s txdone=%s elapsed=%.1f'%(stage3,txdone,time.time()-t_start))
# quiet serial
send_chunk(b'\x03'); time.sleep(0.4)
send_chunked(' '*60+'echo N > /sys/module/printk/parameters/ignore_loglevel\r'); time.sleep(0.6)
send_chunked(' '*60+"echo 1 4 1 7 > /proc/sys/kernel/printk\r"); time.sleep(0.8)
log('quiet sent')
# wait capture
try: rc=cap.wait(timeout=CAP_WAIT); log('capture done rc='+str(rc))
except Exception as e:
    log('capture wait err='+str(e)); cap.kill()
cf.close()
time.sleep(0.5); stop=True; th.join(timeout=2)
open(INSMOD_LOG,'wb').write(bytes(buf))
log('saved '+INSMOD_LOG+' bytes='+str(len(buf)))
