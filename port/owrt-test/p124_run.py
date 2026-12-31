#!/usr/bin/env python3
import os, time, subprocess, glob, threading, sys
BASE='/home/enthlinn/BGW320'; LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
LOGDIR=BASE+'/port/owrt-test/logs'; PS='/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe'
CAP=BASE+'/port/owrt-test/p117_capture.ps1'
TAG=os.environ.get('TAG','p124cap'); DUR=int(os.environ.get('DUR','120'))
buf=bytearray(); stop=False
def collector():
    f=None; pos=0; ino=None
    while not stop:
        try:
            if f is None:
                f=open(LOG,'rb'); st=os.fstat(f.fileno()); pos=st.st_size; ino=st.st_ino
            st=os.stat(LOG)
            if st.st_ino!=ino or st.st_size<pos:
                try:
                    f.seek(pos); buf.extend(f.read())
                except Exception: pass
                f.close(); f=open(LOG,'rb'); pos=0; ino=os.fstat(f.fileno()).st_ino
            f.seek(pos); d=f.read()
            if d: buf.extend(d); pos+=len(d)
        except Exception: pass
        time.sleep(0.1)
    try:
        f.seek(pos); buf.extend(f.read()); f.close()
    except Exception: pass
th=threading.Thread(target=collector,daemon=True); th.start()
def send(b):
    with open(IN+'.tmp','wb') as f: f.write(b)
    os.replace(IN+'.tmp',IN)
before=set(glob.glob('/mnt/c/temp/m7-arp/'+TAG+'-*.etl'))
out=open(LOGDIR+'/'+TAG+'-console.txt','w')
proc=subprocess.Popen([PS,'-NoProfile','-ExecutionPolicy','Bypass','-File',CAP,'-CompId','0','-DurationSec',str(DUR),'-IntervalMs','85','-PingWaitMs','40','-Tag',TAG,'-ExpectBoardMac','20-78-52-C9-7D-3C','-ExpectAltMac','02-00-00-00-00-01'],stdout=out,stderr=subprocess.STDOUT,text=True)
print('capture pid',proc.pid,flush=True)
t0=time.time(); etl=None
while time.time()-t0<15:
    new=set(glob.glob('/mnt/c/temp/m7-arp/'+TAG+'-*.etl'))-before
    if new: etl=sorted(new)[-1]; break
    time.sleep(0.2)
print('etl',etl,'after',round(time.time()-t0,1),flush=True)
time.sleep(0.5)
insmod=('(insmod /lib/modules/6.18.69/xrdp_m3_probe_p124.ko stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 dump_limit=16 max_pkts=0 diag=1 recycle_rings=1 feed_entries=16384 ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 diag_ms=2000 tx_port=1 tx_test=8 tx_gap_ms=500 tx_auto_reply=1 board_ip=192.168.1.77 host_ip=192.168.1.100 src_mac=20:78:52:c9:7d:3c def_flow=1 def_flow_action=2 link_cfg=1 tcam_trap=2; echo $? > /tmp/m3_rc) > /tmp/m3load.log 2>&1 &')
send(insmod.encode()+b'\r')
print('sent insmod at',time.strftime('%H:%M:%S'),flush=True)
deadline=time.time()+95; seen_lport=False; lport_t=None; done=False; lpos=0
while time.time()<deadline:
    time.sleep(2)
    txt=bytes(buf).decode('utf-8','replace').replace('\r','')
    new=txt[lpos:]; lpos=len(txt)
    if new:
        for ln in new.splitlines():
            if any(k in ln for k in ['m3-2026','data_path_init','stage3','tcam_trap','arp-vport','RX#','auto-reply','tx_test','tx: ready','tx: flow','LPORT','lport bring','COPYSTATE','post-lport','bbh_tx','TX flow']):
                print('SER',ln[:300],flush=True)
    if not seen_lport and 'LPORT bring-up done' in txt:
        seen_lport=True; lport_t=time.time(); print('LPORT done at',round(time.time()-t0,1),flush=True)
    if seen_lport and time.time()-lport_t>32: done=True; break
print('done_wait',done,'elapsed',round(time.time()-t0,1),flush=True)
try: rc=proc.wait(timeout=max(5,DUR-(time.time()-t0)+30))
except subprocess.TimeoutExpired: proc.kill(); rc=-9
print('capture rc',rc,flush=True)
time.sleep(1.0); stop=True; th.join(timeout=2)
open(LOGDIR+'/board-p124-insmod.txt','wb').write(bytes(buf))
print('saved',len(buf),flush=True)