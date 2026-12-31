#!/usr/bin/env python3
import os, time, threading, subprocess, glob, sys
BASE='/home/enthlinn/BGW320'
LOGDIR=BASE+'/port/owrt-test/logs'
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
HAP='/home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py'
PS='/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe'
CAP=BASE+'/port/owrt-test/p117_capture.ps1'
DTB=os.environ.get('DTB','k618p122.dtb'); ELF=os.environ.get('ELF','k618p122.elf')
OUT=LOGDIR+'/board-p122.log'
CAP_SEC=int(os.environ.get('CAP_SEC','300'))
TAG=os.environ.get('CAP_TAG','p122cap')
INSN=('(insmod /lib/modules/6.18.69/xrdp_m3_probe.ko stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 '
      'dump_limit=16 max_pkts=64 diag=1 recycle_rings=1 feed_entries=16384 ring34=1 clk_gate_off=1 '
      'ic_timeout_us=500 ic_max_pkt=32 diag_ms=2000 tx_port=1 tx_test=0 tx_gap_ms=500 tx_auto_reply=1 '
      'board_ip=192.168.1.77 host_ip=192.168.1.100 src_mac=20:78:52:c9:7d:3c def_flow=1 def_flow_action=2 '
      'link_cfg=1 tcam_trap=2; echo $? > /tmp/m3_rc) > /tmp/m3load.log 2>&1 &')
def send(b):
    with open(IN+'.tmp','wb') as f: f.write(b)
    os.replace(IN+'.tmp',IN)
# ensure TFTP route .254/32 via if20
psroute="Get-NetRoute -DestinationPrefix '192.168.1.254/32' -InterfaceIndex 20 -ErrorAction SilentlyContinue | Out-Null; if (-not (Get-NetRoute -DestinationPrefix '192.168.1.254/32' -InterfaceIndex 20 -ErrorAction SilentlyContinue)) { New-NetRoute -DestinationPrefix '192.168.1.254/32' -InterfaceIndex 20 -NextHop '0.0.0.0' -RouteMetric 1 -PolicyStore ActiveStore | Out-Null }; (Find-NetRoute -RemoteIPAddress 192.168.1.254 | Select-Object -First 1).InterfaceIndex"
r=subprocess.run([PS,'-NoProfile','-ExecutionPolicy','Bypass','-Command',psroute],capture_output=True,text=True)
print('tftp route ifIndex=',r.stdout.strip(), 'rc=',r.returncode, flush=True)
# start ARP capture loop before power cycle
before=set(glob.glob('/mnt/c/temp/m7-arp/'+TAG+'-*.etl'))
capout=open(LOGDIR+'/p122-capture-console.txt','w')
proc=subprocess.Popen([PS,'-NoProfile','-ExecutionPolicy','Bypass','-File',CAP,'-CompId','0',
    '-DurationSec',str(CAP_SEC),'-IntervalMs','85','-PingWaitMs','40','-Tag',TAG,
    '-ExpectBoardMac','20-78-52-C9-7D-3C','-ExpectAltMac','02-00-00-00-00-01'],
    stdout=capout,stderr=subprocess.STDOUT,text=True)
t0=time.time(); etl=None
while time.time()-t0<20:
    new=set(glob.glob('/mnt/c/temp/m7-arp/'+TAG+'-*.etl'))-before
    if new: etl=sorted(new)[-1]; break
    time.sleep(0.2)
print('capture started pid',proc.pid,'etl',etl,'after',round(time.time()-t0,1),flush=True)
# serial collector
buf=bytearray(); stop=False
def collector():
    f=None; ino=None; pos=0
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
open(OUT,'wb').close()
def dump():
    try: open(OUT,'wb').write(bytes(buf))
    except Exception: pass
print('power off...',flush=True)
subprocess.run(['python3',HAP,'off'],check=False,capture_output=True)
time.sleep(3.0)
on=threading.Thread(target=lambda: subprocess.run(['python3',HAP,'on'],capture_output=True,text=True))
on.start(); time.sleep(0.2)
cfe=False; last=time.time(); dl=time.time()+420
while time.time()<dl:
    send(b'\r'); time.sleep(0.5)
    b=bytes(buf)
    if b'CFE>' in b[-40000:]: cfe=True; break
    if b'root@ImmortalWrt' in b[-40000:] or b'Kernel panic' in b[-40000:]: break
    if time.time()-last>20:
        last=time.time(); dump(); print('cfe wait',round(last-t0),'len',len(b),'tail',repr(b[-80:]),flush=True)
print('cfe',cfe,'waited',round(time.time()-t0),'len',len(buf),flush=True)
if cfe:
    time.sleep(0.5); send(b'\r'); time.sleep(0.8)
    send(b'set_port 1\r'); time.sleep(1.5)
    send(('ldt 192.168.1.100:'+DTB+'\r').encode()); time.sleep(2.0)
    send(('r 192.168.1.100:'+ELF+'\r').encode()); time.sleep(1.5)
    dl=time.time()+180; booted=False; panic=False; last=time.time()
    while time.time()<dl:
        time.sleep(2); b=bytes(buf)
        if b'Kernel panic' in b[-40000:]: panic=True; break
        if b'root@ImmortalWrt' in b[-40000:]: booted=True; break
        if time.time()-last>20:
            last=time.time(); dump(); print('bootwait',round(last-t0),'len',len(b),flush=True)
    print('booted',booted,'panic',panic,flush=True)
else:
    booted=False
if booted:
    time.sleep(1.0)
    send(INSN.encode()+b'\r')
    print('sent insmod at',time.strftime('%H:%M:%S'),'t=',round(time.time()-t0),flush=True)
    dl=time.time()+90; done=False; last=time.time()
    while time.time()<dl:
        time.sleep(2); b=bytes(buf)
        if b'stage3 complete: RX ready' in b[-300000:]:
            done=True; break
        if time.time()-last>15: last=time.time(); dump(); print('insmod wait',round(last-t0),'len',len(b),flush=True)
    print('stage3 complete seen',done,'t=',round(time.time()-t0),flush=True)
    time.sleep(35)
    im=buf.find(b'xrdp_m3: m3-2026')
    if im>=0: open(LOGDIR+'/p122-insmod-slice.txt','wb').write(bytes(buf[im:]))
dump()
print('waiting capture finish...',flush=True)
try: rc=proc.wait(timeout=CAP_SEC+80)
except subprocess.TimeoutExpired: proc.kill(); rc=-9
print('capture rc',rc,'t=',round(time.time()-t0),flush=True)
capout.close()
stop=True; th.join(timeout=2); dump()
print('saved',OUT,len(buf),flush=True)
