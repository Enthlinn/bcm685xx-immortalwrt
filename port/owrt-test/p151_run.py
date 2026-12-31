#!/usr/bin/env python3
# p151 (C1-param): p140 baseline + feed_entries=2048 + max_pkts=0; host ARP120/250ms + ICMP20 Hold45s; periodic dmesg windows
import os, time, threading, subprocess, sys, glob, shutil
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
BASE='/home/enthlinn/BGW320/port/owrt-test/logs'
TAG=os.environ.get('TAG','p151')
KO=os.environ.get('KO','/lib/modules/6.18.69/xrdp_m3_probe.ko')
DIAG_MS=int(os.environ.get('DIAG_MS','2000'))
HOLD_MS=int(os.environ.get('HOLD_MS','45000'))
STAGE3_TIMEOUT=int(os.environ.get('STAGE3_TIMEOUT','150'))
CAP_WAIT=int(os.environ.get('CAP_WAIT','220'))
ARP_COUNT=int(os.environ.get('ARP_COUNT','120'))
ARP_GAP_MS=int(os.environ.get('ARP_GAP_MS','250'))
ICMP_COUNT=int(os.environ.get('ICMP_COUNT','20'))
HW_DUMP_SYSFS=os.environ.get('HW_DUMP_SYSFS','p139_dump')
DUMP_DELAY=float(os.environ.get('DUMP_DELAY','15.0'))
DUMP_WAIT=float(os.environ.get('DUMP_WAIT','2.0'))
QUIET=int(os.environ.get('QUIET','1'))
INSMOD_LOG=f'{BASE}/{TAG}-insmod-console.txt'
RUN_LOG=f'{BASE}/{TAG}-run-console.txt'
CAP_LOG=f'{BASE}/{TAG}-capture-console.txt'
DMESG_LOG=f'{BASE}/{TAG}-dmesg.txt'
PS1_SRC='/home/enthlinn/BGW320/port/owrt-test/p134_arp.ps1'
PS1_WIN='C:\\temp\\m7-arp\\p134_arp.ps1'
RDY_WIN=f'C:\\temp\\m7-arp\\{TAG}cap.ready'
RDY_UNIX=f'/mnt/c/temp/m7-arp/{TAG}cap.ready'
GO_WIN=f'C:\\temp\\m7-arp\\{TAG}cap.go'
GO_UNIX=f'/mnt/c/temp/m7-arp/{TAG}cap.go'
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
    line='['+time.strftime('%H:%M:%S')+'] '+msg
    with open(RUN_LOG,'a') as f: f.write(line+'\n')
    print(line,flush=True)
def wait_for(needle, timeout, start_idx=0):
    t0=time.time(); nb=needle.encode() if isinstance(needle,str) else needle
    while time.time()-t0<timeout:
        if nb in data()[start_idx:]: return True, time.time()-t0
        time.sleep(0.12)
    return False, time.time()-t0
def slice_between(b, begin, end):
    i=b.rfind(begin)
    if i<0: return b''
    j=b.rfind(end)
    if j<0 or j<=i: return b''
    return b[i+len(begin):j]
for p in (INSMOD_LOG,CAP_LOG,DMESG_LOG,RDY_UNIX,GO_UNIX):
    if os.path.exists(p): os.remove(p)
open(RUN_LOG,'w').close()
th=threading.Thread(target=collector,daemon=True); th.start()
p1='stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 dump_limit=32 max_pkts=0 diag=1 recycle_rings=1'
p2='feed_entries=2048 ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 diag_ms='+str(DIAG_MS)+' tx_port=1 tx_test=8 tx_delay_ms=10000 tx_auto_reply=1'
p3='src_mac=20:78:52:c9:7d:3c board_ip=192.168.1.77 host_ip=192.168.1.100 early_trace=1 early_trace_mode=1 early_trace_task=13 early_trace_wakeup_log=1 early_trace_wrap=1'
p4='tcam_trap=2 tcam_post_lport=1 context_cfg=1 def_flow=1 def_flow_action=2'
p5='link_cfg=0 phy_init=0 phy_poll=0'
log('P151/C1-param params: p140 baseline + feed_entries=2048 max_pkts=0 rx_budget=16 dump_limit=32 diag_ms=2000 early_trace=1; TX_TEST=8 tx_delay=10000 HOLD_MS=%d ARP=%d/%dms ICMP=%d HW_DUMP_SYSFS=%s'%(HOLD_MS,ARP_COUNT,ARP_GAP_MS,ICMP_COUNT,HW_DUMP_SYSFS))
send_chunk(b'\r'); time.sleep(0.3)
send_chunked('echo P151""RDY\r'); ok,dt=wait_for('P151RDY',8); log('shell ready ok=%s dt=%.1f'%(ok,dt))
if not ok:
    send_chunk(b'\x03'); time.sleep(0.3); send_chunked('echo P151""RDY2\r'); ok,dt=wait_for('P151RDY2',8); log('shell ready retry ok=%s'%ok)
idx0=len(data())
send_chunked('if ! lsmod | grep -q bcm_lport_phys; then insmod /lib/modules/6.18.69/bcm_lport_phys.ko; fi; echo P151""LPOK\r'); ok,dt=wait_for('P151LPOK',8,idx0); log('lport preload ok=%s dt=%.1f'%(ok,dt))
send_chunked('echo Y > /sys/module/printk/parameters/ignore_loglevel; echo 7 4 1 7 > /proc/sys/kernel/printk; echo P151""LOGOK\r'); ok,dt=wait_for('P151LOGOK',6); log('loglevel Y/7 ok=%s'%ok)
send_chunked('dmesg -c > /dev/null; echo P151""DMCLR\r'); ok,dt=wait_for('P151DMCLR',6); log('dmesg clear ok=%s'%ok)
shutil.copyfile(PS1_SRC,'/mnt/c/temp/m7-arp/p134_arp.ps1')
cf=open(CAP_LOG,'wb')
ps=['/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe','-NoProfile','-ExecutionPolicy','Bypass','-File',PS1_WIN,'-CompId','0','-ArpCount',str(ARP_COUNT),'-BurstMs',str(ARP_GAP_MS),'-IcmpCount',str(ICMP_COUNT),'-HoldMs',str(HOLD_MS),'-V6Mcast','0','-Tag',TAG+'cap','-ReadyFile',RDY_WIN,'-GoFile',GO_WIN]
cap=subprocess.Popen(ps,stdout=cf,stderr=subprocess.STDOUT)
log('capture script started pid=%d HoldMs=%d'%(cap.pid,HOLD_MS))
ready=False; t0=time.time()
while time.time()-t0<15:
    if os.path.exists(RDY_UNIX): ready=True; break
    time.sleep(0.05)
log('pktmon ready=%s wait=%.2fs'%(ready,time.time()-t0))
if not ready:
    log('ERROR pktmon ready file not seen; aborting')
    cap.kill(); stop=True; th.join(timeout=2); sys.exit(2)
# start host traffic immediately (before insmod)
open(GO_UNIX,'w').write('go')
log('GO written pre-insmod at '+time.strftime('%H:%M:%S'))
send_chunked("P1='"+p1+"'\r"); time.sleep(0.20)
send_chunked("P2='"+p2+"'\r"); time.sleep(0.20)
send_chunked("P3='"+p3+"'\r"); time.sleep(0.20)
send_chunked("P4='"+p4+"'\r"); time.sleep(0.20)
send_chunked("P5='"+p5+"'\r"); time.sleep(0.25)
log('sending insmod at '+time.strftime('%H:%M:%S'))
idx_before=len(data()); t_ins=time.time()
send_chunked('(insmod '+KO+' $P1 $P2 $P3 $P4 $P5; echo $? > /tmp/'+TAG+'_rc) > /tmp/'+TAG+'_insmod.log 2>&1 &\r')
stage3=False; armed=False; lp=False; loaded=False; txdone=False; stage3_t=None
dl=t_ins+STAGE3_TIMEOUT
while time.time()<dl:
    time.sleep(0.12)
    s=data()[idx_before:]
    if not loaded and b'm3-2026-12-26-p140 loaded' in s:
        loaded=True; log('module loaded marker seen +%.2fs'%(time.time()-t_ins))
    if not armed and b'earlytrace ARMED' in s:
        armed=True; log('earlytrace ARMED seen +%.2fs'%(time.time()-t_ins))
    if not lp and b'LPORT bring-up done' in s:
        lp=True; log('LPORT bring-up done seen +%.2fs'%(time.time()-t_ins))
    if not txdone and b'tx_test: done sent=' in s:
        txdone=True; log('tx_test done seen +%.2fs'%(time.time()-t_ins))
    if b'RX ready + LPORT bring-up OK' in s:
        stage3=True; stage3_t=time.time(); log('stage3 complete RX+LPORT seen +%.2fs'%(time.time()-t_ins)); break
if not stage3:
    log('ERROR stage3 complete RX+LPORT NOT seen within %ds'%STAGE3_TIMEOUT)
    stop=True; th.join(timeout=2); open(INSMOD_LOG,'wb').write(bytes(buf)); sys.exit(3)
if not armed: log('WARN earlytrace ARMED not seen')
# wait until stage3+DUMP_DELAY and tx_test done
while time.time()-stage3_t<DUMP_DELAY:
    if not txdone and b'tx_test: done sent=' in data()[idx_before:]:
        txdone=True; log('tx_test done seen while waiting +%.2fs'%(time.time()-t_ins))
    time.sleep(0.2)
if b'tx_test: done sent=' in data()[idx_before:]:
    if not txdone: log('tx_test done confirmed in console')
else:
    log('WARN tx_test done line not seen')
time.sleep(0.5)
# quiet console before dumps
quiet_ok=False
if QUIET:
    send_chunk(b'\x03'); time.sleep(0.4)
    for attempt in range(8):
        send_chunked(' '*120+'echo N > /sys/module/printk/parameters/ignore_loglevel\r'); time.sleep(0.40)
        send_chunked(' '*120+'echo 1 4 1 7 > /proc/sys/kernel/printk\r'); time.sleep(0.75)
        idx_q=len(data())
        send_chunked(' '*80+'echo P151""QCHK$(cat /sys/module/printk/parameters/ignore_loglevel)_$(cat /proc/sys/kernel/printk)\r'); time.sleep(0.75)
        s=data()[idx_q:]
        if b'P151QCHK' in s and b'N_1 4 1 7' in s:
            quiet_ok=True; log('quiet confirmed attempt=%d'%(attempt+1)); break
        send_chunk(b'\x03'); time.sleep(0.3)
    if not quiet_ok: log('quiet NOT confirmed')
# save the early-load dmesg (before quiet) as window 00, then start periodic windows
idx_dc=len(data()); send_chunked('dmesg -c > /tmp/'+TAG+'_w00.txt; echo P151""DCCLR $(wc -c < /tmp/'+TAG+'_w00.txt)\r'); ok,dt=wait_for('P151DCCLR',8,idx_dc); log('early dmesg window00 saved ok=%s dt=%.2f'%(ok,dt))
# periodic dmesg windows: full live timer printk ~6.3KB/s + auto-reply; 8s window (~60KB) fits 128KB ring
sentinel='P151'
idx_loop=len(data())
loop_cmd=('(i=0; while [ $i -lt 16 ]; do sleep 8; i=$((i+1)); n=$(printf %02d $i); '
          'dmesg -c > /tmp/'+TAG+'_w$n.txt; done) & echo $! > /tmp/'+TAG+'_looppid; '
          'echo P151""LOOPOK\r')
send_chunked(loop_cmd)
ok,dt=wait_for('P151LOOPOK',8,idx_loop); log('snapshot loop started ok=%s dt=%.2f'%(ok,dt))
log('waiting capture to finish')
try:
    rc=cap.wait(timeout=CAP_WAIT); log('capture done rc='+str(rc))
except Exception as e:
    log('capture wait err='+str(e)); cap.kill()
cf.close(); time.sleep(0.5)
cands=sorted(glob.glob('/mnt/c/temp/m7-arp/'+TAG+'cap-*-report.txt'), key=os.path.getmtime)
if cands:
    rep=cands[-1]; shutil.copyfile(rep, f'{BASE}/{TAG}-cap-report.txt')
    utf=rep[:-len('-report.txt')]+'.utf8.txt'; etl=rep[:-len('-report.txt')]+'.etl'
    if os.path.exists(utf): shutil.copyfile(utf, f'{BASE}/{TAG}-cap-pktmon-utf8.txt')
    if os.path.exists(etl): shutil.copyfile(etl, f'{BASE}/{TAG}-cap.etl')
    log('copied capture report='+rep)
else: log('no capture report found')
# stop snapshot loop
idx_ws=len(data())
send_chunked('kill $(cat /tmp/'+TAG+'_looppid) 2>/dev/null; sleep 0.3; echo P151""WSTOP $(ls /tmp/'+TAG+'_w*.txt 2>/dev/null | wc -l)\r')
ok,dt=wait_for('P151WSTOP',10,idx_ws); log('snapshot loop stopped ok=%s dt=%.2f'%(ok,dt))
# final state at end of host capture
idx_fs=len(data())
send_chunked('echo P151""FS_BEGIN; echo RC=$(cat /tmp/'+TAG+'_rc 2>/dev/null); cat /proc/interrupts | grep -E "xrdp|36:|39:|40:|52:|53:|54:"; cat /proc/uptime; echo P151""FS_END\r')
t0=time.time()
while time.time()-t0<8:
    time.sleep(0.15)
    if b'P151FS_END' in data()[idx_fs:]: break
fs=slice_between(data()[idx_fs:], b'P151FS_BEGIN', b'P151FS_END')
if fs: open(f'{BASE}/{TAG}-final-state.txt','wb').write(fs); log('final state saved bytes=%d'%len(fs))
# full-load point-in-time dumps: P139 + earlytrace, saved in final window w99 (dmesg cleared first)
idx_clr2=len(data()); send_chunked('dmesg -c > /dev/null; echo P151""CLR2\r'); ok,dt=wait_for('P151CLR2',8,idx_clr2); log('pre-dump dmesg cleared ok=%s'%ok)
idx_hw=len(data())
send_chunked('echo 1 > /sys/module/xrdp_m3_probe/parameters/'+HW_DUMP_SYSFS+'; echo P151""HWDONE=$?\r')
ok,dt=wait_for('P151HWDONE=',15,idx_hw); log('HW dump sysfs=%s trigger ok=%s dt=%.2f'%(HW_DUMP_SYSFS,ok,dt))
time.sleep(DUMP_WAIT)
idx_tr=len(data())
send_chunked('echo 1 > /sys/module/xrdp_m3_probe/parameters/rnr_trace_early_dump; echo P151""TRRC=$?\r')
ok,dt=wait_for('P151TRRC=',20,idx_tr); log('early trace dump trigger ok=%s dt=%.2f'%(ok,dt))
okd,dt2=wait_for('earlytrace dump done',8,idx_tr); log('earlytrace dump done seen=%s dt=%.2f'%(okd,dt2))
time.sleep(2.0)
idx_dm=len(data())
send_chunked('dmesg -c > /tmp/'+TAG+'_w99.txt; echo P151""DMSAVED $(wc -c < /tmp/'+TAG+'_w99.txt)\r')
ok,dt=wait_for('P151DMSAVED',10,idx_dm); log('final dmesg window99 saved ok=%s dt=%.2f'%(ok,dt))
# cat all snapshot windows for host-side analysis
idx_wc=len(data())
send_chunked('echo P151""W_BEGIN; for f in /tmp/'+TAG+'_w*.txt; do echo "=== $f $(wc -c < $f) ==="; cat $f; done; echo P151""W_END\r')
t0=time.time()
while time.time()-t0<200:
    time.sleep(0.25)
    if b'P151W_END' in data()[idx_wc:]: break
win=slice_between(data()[idx_wc:], b'P151W_BEGIN', b'P151W_END')
if win:
    open(f'{BASE}/{TAG}-dmesg-windows.txt','wb').write(win)
    log('dmesg windows bytes=%d saved=%s'%(len(win), f'{BASE}/{TAG}-dmesg-windows.txt'))
else:
    log('WARN dmesg windows slice empty')
stop=True; th.join(timeout=2)
allb=bytes(buf); open(INSMOD_LOG,'wb').write(allb)
kok=[]
for key in (b'stage3 complete',b'RX#',b'earlytrace',b'P151',b'P139',b'tx_test',b'bbh_tx',b'COPYSTATE',b'LPORT bring-up done',b'bcm_gbpm',b'various[6]',b'feed16'):
    n=allb.count(key)
    if n: kok.append(key.decode(errors='replace')+'='+str(n))
log('console key counts: '+', '.join(kok))
log('saved console bytes='+str(len(allb)))
log('DONE')
