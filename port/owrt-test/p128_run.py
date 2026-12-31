#!/usr/bin/env python3
import os,time,threading,subprocess,sys,re,shutil,glob
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
L='/home/enthlinn/BGW320/port/owrt-test/logs'
buf=bytearray(); run=True; t0=time.time()
def send(b):
    if isinstance(b,str): b=b.encode()
    with open(IN+'.tmp','wb') as f: f.write(b)
    os.replace(IN+'.tmp',IN)
def collector():
    f=None; ino=None; pos=0
    while run:
        try:
            if f is None:
                f=open(LOG,'rb'); st=os.fstat(f.fileno()); pos=st.st_size; ino=st.st_ino
            st=os.stat(LOG)
            if st.st_ino!=ino or st.st_size<pos:
                try: f.seek(pos); buf.extend(f.read())
                except Exception: pass
                f.close(); f=open(LOG,'rb'); pos=0; ino=os.fstat(f.fileno()).st_ino
            f.seek(pos); d=f.read()
            if d: buf.extend(d); pos+=len(d)
        except Exception: pass
        time.sleep(0.05)
def txt(): return bytes(buf).decode('utf-8','ignore').replace('\r','')
threading.Thread(target=collector,daemon=True).start()
# wake console and confirm root
for _ in range(4): send(b'\r'); time.sleep(0.4)
send(' '*40+'echo P128ROOTOK\r'); time.sleep(1.0)
print('rootcheck', 'P128ROOTOK' in txt(), 'len', len(buf), flush=True)
# insmod params
P=' '.join([
 'stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 dump_limit=16 max_pkts=0',
 'diag=1 recycle_rings=1 feed_entries=16384 ring34=1 clk_gate_off=1',
 'ic_timeout_us=500 ic_max_pkt=32 diag_ms=0 tx_port=1 tx_test=0 tx_gap_ms=500 tx_auto_reply=1',
 'board_ip=192.168.1.77 host_ip=192.168.1.100 src_mac=20:78:52:c9:7d:3c',
 'def_flow=1 def_flow_action=2 link_cfg=1 tcam_trap=0 ing_filter_mask=0x1000 ing_filter_action=0x1000'])
cmd='(insmod /lib/modules/6.18.69/xrdp_m3_probe_p126.ko '+P+'; echo $? > /tmp/p128_rc) > /tmp/p128_dmesg.log 2>&1 &'
print('sending insmod', flush=True)
send(' '*20+cmd+'\r')
# early check insmod ing_filter log or failure
tpre=time.time(); early=''
while time.time()-tpre<14:
    time.sleep(0.7)
    s0=txt()
    for pat in ['ing_filter profile=','invalid ing_filter','action bits outside mask','profile set failed','Loaded parameters','loaded']:
        if pat in s0: early=pat
    if any(x in s0 for x in ['invalid ing_filter','action bits outside mask','profile set failed']):
        break
    if 'ing_filter profile=' in s0 and ('stage3 complete' in s0 or 'LPORT bring-up done' in s0):
        break
print('earlycheck', early, 'len', len(buf), flush=True)
if any(x in txt() for x in ['invalid ing_filter','action bits outside mask','profile set failed']):
    out=txt(); open(L+'/p128-insmod-console.txt','w').write(out)
    send(' '*30+'cat /tmp/p128_rc; echo P128END\r'); time.sleep(1.5)
    print('EARLY_FAIL', flush=True)
    run=False; raise SystemExit(3)
# wait for LPORT done
t1=time.time(); lport=False
while time.time()-t1<100:
    time.sleep(1.0)
    s=txt()
    if 'LPORT bring-up done' in s or 'LPORT bring-up FAILED' in s: lport=True; break
    if time.time()-t1>5 and 'stage3 complete' in s and 'LPORT bring-up done' in s: lport=True; break
print('lport',lport,'elapsed',round(time.time()-t1,1),'len',len(buf), flush=True)
time.sleep(1.0)
# host capture: 20 ARP + 10 ping
ps='/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe'
script='C:\\temp\\m7-arp\\p125_capture.ps1'
cap=subprocess.run([ps,'-NoProfile','-ExecutionPolicy','Bypass','-File',script,'-CompId','0','-ArpCount','20','-PingCount','10','-PingWaitMs','500','-Tag','p128cap'],capture_output=True,text=True,timeout=120)
open(L+'/p128-cap-console.txt','w').write(cap.stdout+'\nSTDERR:\n'+cap.stderr)
print('capture done rc',cap.returncode,'elapsed',round(time.time()-t1,1), flush=True)
time.sleep(2.0)
# one diag dump + dmesg snapshot
send(' '*30+'echo 1 > /sys/module/xrdp_m3_probe/parameters/diag_dump\r'); time.sleep(2.0)
send(' '*30+'dmesg -c > /tmp/p128diag.txt; wc -l /tmp/p128diag.txt; echo P128DIAGDONE\r'); time.sleep(2.0)
send(' '*30+'cat /proc/interrupts | grep -E "xrdp|36:|39:|40:|52:|53:|54:"; cat /tmp/p128_rc; echo P128END\r'); time.sleep(2.0)
send(' '*30+'cat /tmp/p128diag.txt; echo P128DIAGEND\r'); time.sleep(3.0)
run=False; time.sleep(0.3)
out=txt()
open(L+'/p128-insmod-console.txt','w').write(out)
print('console saved',len(out),'lines',out.count('\n'), flush=True)
for pat in ['bridge hash','tcam_trap','RX#','auto-reply','tx_test','LPORT bring-up','stage3 complete','P128ROOTOK','P128END','sa_en','vport']:
    c=out.count(pat); print('COUNT',pat,c, flush=True)
# copy latest capture files
for f in sorted(glob.glob('/mnt/c/temp/m7-arp/p128cap-*-report.txt'))[-1:]:
    shutil.copy(f,L+'/p128-cap-report.txt'); print('copied',f, flush=True)
for f in sorted(glob.glob('/mnt/c/temp/m7-arp/p128cap-*.utf8.txt'))[-1:]:
    shutil.copy(f,L+'/p128-cap-pktmon-utf8.txt'); print('copied',f, flush=True)
for f in sorted(glob.glob('/mnt/c/temp/m7-arp/p128cap-*.etl'))[-1:]:
    shutil.copy(f,L+'/p128-cap.etl'); print('copied',f, flush=True)
print('ALLDONE', flush=True)