#!/usr/bin/env python3
import os, time, subprocess, glob
BASE='/home/enthlinn/BGW320'
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
LOGDIR=BASE+'/port/owrt-test/logs'
PS='/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe'
CAP=BASE+'/port/owrt-test/p117_capture.ps1'
def send(b):
    with open(IN+'.tmp','wb') as f: f.write(b)
    os.replace(IN+'.tmp',IN)
def full():
    with open(LOG,'rb') as f: return f.read()
pos=len(full())
before=set(glob.glob('/mnt/c/temp/m7-arp/p123cap-*.etl'))
out=open(LOGDIR+'/p123-capture-console.txt','w')
proc=subprocess.Popen([PS,'-NoProfile','-ExecutionPolicy','Bypass','-File',CAP,'-CompId','0','-DurationSec','150','-IntervalMs','80','-PingWaitMs','50','-Tag','p123cap','-ExpectBoardMac','20-78-52-C9-7D-3C','-ExpectAltMac','02-00-00-00-00-01'],stdout=out,stderr=subprocess.STDOUT,text=True)
print('started capture pid',proc.pid,flush=True)
t0=time.time(); etl=None
while time.time()-t0<20:
    new=set(glob.glob('/mnt/c/temp/m7-arp/p123cap-*.etl'))-before
    if new: etl=sorted(new)[-1]; break
    time.sleep(0.2)
print('etl',etl,'after',round(time.time()-t0,1),'s',flush=True)
time.sleep(0.5)
insmod=('(insmod /lib/modules/6.18.69/xrdp_m3_probe.ko stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 dump_limit=16 max_pkts=64 diag=1 recycle_rings=1 feed_entries=16384 ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 diag_ms=2000 tx_port=1 tx_test=8 tx_gap_ms=500 tx_auto_reply=1 board_ip=192.168.1.77 host_ip=192.168.1.100 src_mac=20:78:52:c9:7d:3c def_flow=1 def_flow_action=2 link_cfg=1 tcam_trap=2 vport_sa_lookup=0; echo $? > /tmp/m3_rc) > /tmp/m3load.log 2>&1 &')
send(insmod.encode()+b'\r')
print('sent insmod at',time.strftime('%H:%M:%S'),flush=True)
deadline=time.time()+150; pos2=pos
lport_done=None; tx_done=None
while time.time()<deadline:
    time.sleep(2)
    d=full()
    if len(d)<pos2: pos2=0
    new=d[pos2:]
    if new:
        txt=new.decode('utf-8','replace').replace('\r','')
        for ln in txt.splitlines():
            if any(k in ln for k in ['vport_cfg','sa_en','tx: ready','tx_test','tx_path','TX flow','stage3','RX#','LPORT','bbh_tx','link_cfg','m3_rc','done sent','auto-reply','tcam_trap']):
                print('SER',ln[:300],flush=True)
        pos2=len(d)
    if lport_done is None and b'LPORT bring-up done' in d[pos:]:
        lport_done=time.time(); print('lport done at',round(lport_done-t0,1),flush=True)
    if tx_done is None and b'tx_test: done' in d[pos:]:
        tx_done=time.time(); print('tx_test done at',round(tx_done-t0,1),flush=True)
    if lport_done and time.time()-lport_done>24:
        print('post-lport wait done',flush=True); break
print('lport_done',lport_done is not None,'tx_done',tx_done is not None,'wait capture...',flush=True)
try: rc=proc.wait(timeout=100)
except subprocess.TimeoutExpired: proc.kill(); rc=-9
print('capture rc',rc,flush=True)
time.sleep(1.0)
d=full(); open(LOGDIR+'/board-p123-insmod.txt','wb').write(d)
print('full_serial_saved',len(d),flush=True)