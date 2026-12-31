#!/usr/bin/env python3
import os, time, subprocess, glob, sys
BASE='/home/enthlinn/BGW320'
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
LOGDIR=BASE+'/port/owrt-test/logs'
PS='/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe'
CAP=BASE+'/port/owrt-test/p117_capture.ps1'
def send(b):
    with open(IN,'wb') as f: f.write(b)
def full():
    with open(LOG,'rb') as f: return f.read()
pos=len(full())
before=set(glob.glob('/mnt/c/temp/m7-arp/p119cap-*.etl'))
out=open(LOGDIR+'/p119-capture-console.txt','w')
proc=subprocess.Popen([PS,'-NoProfile','-ExecutionPolicy','Bypass','-File',CAP,'-CompId','0','-DurationSec','75','-IntervalMs','80','-PingWaitMs','50','-Tag','p119cap'],stdout=out,stderr=subprocess.STDOUT,text=True)
print('started capture pid',proc.pid,flush=True)
t0=time.time(); etl=None
while time.time()-t0<15:
    new=set(glob.glob('/mnt/c/temp/m7-arp/p119cap-*.etl'))-before
    if new: etl=sorted(new)[-1]; break
    time.sleep(0.2)
print('etl',etl,'after',round(time.time()-t0,1),'s',flush=True)
time.sleep(0.5)
insmod=('(insmod /lib/modules/6.18.69/xrdp_m3_probe.ko stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 dump_limit=16 max_pkts=64 diag=1 recycle_rings=1 feed_entries=16384 ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 diag_ms=2000 tx_port=1 tx_test=4 tx_gap_ms=800 tx_auto_reply=1 board_ip=192.168.1.77 host_ip=192.168.1.100 def_flow=1 def_flow_action=2 link_cfg=1 tcam_trap=0 sa_flush_ms=200 sa_flush_all=1; echo $? > /tmp/m3_rc) > /tmp/m3load.log 2>&1 &')
send(insmod.encode()+b'\r')
print('sent insmod at',time.strftime('%H:%M:%S'),flush=True)
deadline=time.time()+130; last_print=0; last_len=pos
while time.time()<deadline:
    time.sleep(2)
    d=full()
    if len(d)<last_len: pos=len(d)
    new=d[pos:]
    if new:
        txt=new.decode('utf-8','replace').replace('\r','')
        for ln in txt.splitlines():
            if any(k in ln for k in ['tcam','TCAM','ctx','stage3','RX#','tx_test','tx_path','lport','insmod','def_flow','link_cfg','trap','ring3','rx3']):
                print('SER',ln[:300],flush=True)
        pos=len(d)
    if b'tx_test: done' in d[pos-20000:]:
        print('tx_test done at',round(time.time()-t0,1),flush=True); break
print('wait capture...',flush=True)
try: rc=proc.wait(timeout=60)
except subprocess.TimeoutExpired: proc.kill(); rc=-9
print('capture rc',rc,flush=True)
time.sleep(1.0)
d=full(); open(LOGDIR+'/board-p119-insmod.txt','wb').write(d)
print('full_serial_saved',len(d),flush=True)