#!/usr/bin/env python3
import os, time, threading, subprocess, sys, glob, shutil
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
BASE='/home/enthlinn/BGW320/port/owrt-test/logs'
TAG=os.environ.get('TAG','p132')
ITERS=os.environ.get('CAP_ITERS','90')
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
open(INSMOD_LOG,'wb').close(); open(RUN_LOG,'w').close()
th=threading.Thread(target=collector,daemon=True); th.start()
p1='stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 dump_limit=16 max_pkts=64 diag=1 recycle_rings=1'
p2='feed_entries=16384 ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 diag_ms=2000 tx_port=1 tx_test=8 tx_gap_ms=500'
p3='tx_auto_reply=1 board_ip=192.168.1.77 host_ip=192.168.1.100 src_mac=20:78:52:c9:7d:3c def_flow=1 def_flow_action=2 link_cfg=0'
p4='tcam_trap=2 tcam_post_lport=1 context_cfg=1 phy_init=0 phy_poll=0 cpu_redirect_mode=0'
params=' '.join([p1,p2,p3,p4])
log('P132 params='+params)
ps=['/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe','-NoProfile','-ExecutionPolicy','Bypass','-File','C:\\temp\\m7-arp\\p130_capture.ps1','-CompId','0','-Iterations',ITERS,'-SleepMs','500','-IcmpEvery','0','-Tag',TAG+'cap']
cf=open(CAP_LOG,'wb')
cap=subprocess.Popen(ps,stdout=cf,stderr=subprocess.STDOUT)
log('capture started pid='+str(cap.pid))
time.sleep(7.5)
log('sending insmod at '+time.strftime('%H:%M:%S'))
send_chunked("P1='"+p1+"'\r"); time.sleep(0.25)
send_chunked("P2='"+p2+"'\r"); time.sleep(0.25)
send_chunked("P3='"+p3+"'\r"); time.sleep(0.25)
send_chunked("P4='"+p4+"'\r"); time.sleep(0.35)
cmd='(insmod /lib/modules/6.18.69/xrdp_m3_probe.ko $P1 $P2 $P3 $P4; echo $? > /tmp/'+TAG+'_rc) > /tmp/'+TAG+'_insmod.log 2>&1 &\r'
send_chunked(cmd)
t_start=time.time(); stage3=None; txdone=None; lport=None; dl=time.time()+95
while time.time()<dl:
    time.sleep(0.5)
    s=data()
    if lport is None and b'LPORT bring-up done' in s:
        lport=time.time()-t_start; log('LPORT done seen after %.1fs'%lport)
    if stage3 is None and b'stage3 complete' in s:
        stage3=time.time()-t_start; log('stage3 complete seen after %.1fs'%stage3)
    if txdone is None and b'tx_test: done' in s:
        txdone=time.time()-t_start; log('tx_test done seen after %.1fs'%txdone)
    if stage3 is not None and (time.time()-t_start) >= stage3+25:
        break
log('stage3=%s txdone=%s lport=%s elapsed=%.1f'%(stage3,txdone,lport,time.time()-t_start))
send_chunk(b'\x03'); time.sleep(0.4)
quiet_ok=False
for attempt in range(4):
    send_chunked(' '*120+'echo N > /sys/module/printk/parameters/ignore_loglevel\r'); time.sleep(0.5)
    send_chunked(' '*120+"echo 1 4 1 7 > /proc/sys/kernel/printk\r"); time.sleep(0.7)
    send_chunked(' '*80+'echo QUIETCHK$(cat /sys/module/printk/parameters/ignore_loglevel)_$(cat /proc/sys/kernel/printk)\r'); time.sleep(0.7)
    s=data()
    if b'QUIETCHK' in s and b'N_1 4 1 7' in s[-30000:]:
        log('quiet confirmed attempt='+str(attempt+1)); quiet_ok=True; break
    send_chunk(b'\x03'); time.sleep(0.3)
if not quiet_ok: log('quiet NOT confirmed; continuing')
log('waiting capture to finish')
try:
    rc=cap.wait(timeout=CAP_WAIT); log('capture done rc='+str(rc))
except Exception as e:
    log('capture wait err='+str(e)); cap.kill()
cf.close()
time.sleep(0.6); stop=True; th.join(timeout=2)
open(INSMOD_LOG,'wb').write(bytes(buf))
log('saved insmod console bytes='+str(len(buf)))
cands=sorted(glob.glob('/mnt/c/temp/m7-arp/'+TAG+'cap-*-report.txt'), key=os.path.getmtime)
if cands:
    rep=cands[-1]
    shutil.copyfile(rep, f'{BASE}/{TAG}-cap-report.txt')
    utf=rep[:-len('-report.txt')]+'.utf8.txt'
    if os.path.exists(utf):
        shutil.copyfile(utf, f'{BASE}/{TAG}-cap-pktmon-utf8.txt')
        board=[]
        for ln in open(utf, errors='ignore'):
            if '20-78-52-C9-7D-3C' in ln.upper() or '192.168.1.77' in ln:
                board.append(ln.rstrip())
        open(f'{BASE}/{TAG}-cap-arp-lines.txt','w').write('\n'.join(board)+'\n')
    log('copied report='+rep)
else:
    log('no capture report found')
log('DONE')
