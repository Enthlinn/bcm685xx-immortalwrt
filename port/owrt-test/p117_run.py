#!/usr/bin/env python3
import os, time, subprocess, glob
BASE='/home/enthlinn/BGW320'
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
LOGDIR=BASE+'/port/owrt-test/logs'
PS='/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe'
CAP=BASE+'/port/owrt-test/p117_capture.ps1'
def read_new(pos):
    with open(LOG,'rb') as f:
        f.seek(pos); return f.read()
def send(b):
    with open(IN,'wb') as f: f.write(b)
pos=os.path.getsize(LOG)
before=set(glob.glob('/mnt/c/temp/m7-arp/p117cap-*.etl'))
out=open(LOGDIR+'/p117-capture-console.txt','w')
proc=subprocess.Popen([PS,'-NoProfile','-ExecutionPolicy','Bypass','-File',CAP,'-DurationSec','55','-IntervalMs','100','-PingWaitMs','60','-Tag','p117cap'],stdout=out,stderr=subprocess.STDOUT,text=True)
print('started capture pid',proc.pid,flush=True)
t0=time.time(); etl=None
while time.time()-t0<12:
    new=set(glob.glob('/mnt/c/temp/m7-arp/p117cap-*.etl'))-before
    if new: etl=sorted(new)[-1]; break
    time.sleep(0.2)
print('etl',etl,'after',round(time.time()-t0,1),'s',flush=True)
time.sleep(1.0)
insmod=('(insmod /lib/modules/6.18.69/xrdp_m3_probe.ko stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 dump_limit=16 max_pkts=64 diag=1 recycle_rings=1 feed_entries=16384 ring34=0 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 diag_ms=2000 tx_port=1 tx_test=8 tx_gap_ms=500 tx_auto_reply=1 board_ip=192.168.1.77 host_ip=192.168.1.100; echo $? > /tmp/m3_rc) > /tmp/m3load.log 2>&1 &')
send(insmod.encode()+b'\r')
print('sent insmod at',time.strftime('%H:%M:%S'),flush=True)
deadline=time.time()+70; done=False
while time.time()<deadline:
    time.sleep(2); d=read_new(pos)
    if b'tx_test: done' in d or b'stage3 complete' in d:
        if b'tx_test: done' in d:
            done=True; print('tx_test done at',round(time.time()-t0,1),flush=True); break
print('wait capture...',flush=True)
rc=proc.wait(timeout=60)
print('capture rc',rc,flush=True)
time.sleep(1.0)
d=read_new(pos)
open(LOGDIR+'/board-p117-insmod.txt','wb').write(d)
print('serial_slice',len(d),flush=True)
# print key lines
text=d.decode('utf-8','replace').replace('\r','')
for ln in text.splitlines():
    if any(k in ln for k in ['xrdp_m3:','stage3','RX#','tx_test','tx_path','lport','Register','IRQ','irq','rc=']):
        print(ln[:300])