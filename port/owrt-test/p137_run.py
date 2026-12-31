#!/usr/bin/env python3
# p137: TX 8/8 with tx_delay_ms=12000 + early_trace wakeup_log=1 + new diag
import os, time, threading, subprocess, sys, glob, shutil, re
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
BASE='/home/enthlinn/BGW320/port/owrt-test/logs'
TAG=os.environ.get('TAG','p137')
KO=os.environ.get('KO','/lib/modules/6.18.69/xrdp_m3_probe.ko')
TX_TEST=int(os.environ.get('TX_TEST','8'))
TX_DELAY=int(os.environ.get('TX_DELAY','12000'))
DIAG_MS=int(os.environ.get('DIAG_MS','2000'))
HOLD_MS=int(os.environ.get('HOLD_MS','60000'))
STAGE3_TIMEOUT=int(os.environ.get('STAGE3_TIMEOUT','150'))
TXDONE_TIMEOUT=int(os.environ.get('TXDONE_TIMEOUT','60'))
CAP_WAIT=int(os.environ.get('CAP_WAIT','80'))
EARLY_EXTRA=int(os.environ.get('EARLY_EXTRA','1'))
QUIET=int(os.environ.get('QUIET','1'))
INSMOD_LOG=f'{BASE}/{TAG}-insmod-console.txt'
RUN_LOG=f'{BASE}/{TAG}-run-console.txt'
CAP_LOG=f'{BASE}/{TAG}-capture-console.txt'
DMESG_LOG=f'{BASE}/{TAG}-dmesg.txt'
PS1_SRC='/home/enthlinn/BGW320/port/owrt-test/p134_arp.ps1'
PS1_WIN='C:\\temp\\m7-arp\\p134_arp.ps1'
RDY_WIN='C:\\temp\\m7-arp\\p137cap.ready'
RDY_UNIX='/mnt/c/temp/m7-arp/p137cap.ready'
LINKWATCH_WIN='C:\\temp\\m7-arp\\p137-link-watch.txt'
LINKWATCH_UNIX='/mnt/c/temp/m7-arp/p137-link-watch.txt'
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
for p in (INSMOD_LOG,CAP_LOG,DMESG_LOG,RDY_UNIX,LINKWATCH_UNIX):
    if os.path.exists(p): os.remove(p)
open(RUN_LOG,'w').close()
th=threading.Thread(target=collector,daemon=True); th.start()
p1='stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 dump_limit=16 max_pkts=64 diag=1 recycle_rings=1'
p2='feed_entries=16384 ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 diag_ms='+str(DIAG_MS)+' tx_port=1 tx_test='+str(TX_TEST)+' tx_gap_ms=500'
p3='tx_auto_reply=1 board_ip=192.168.1.77 host_ip=192.168.1.100 src_mac=20:78:52:c9:7d:3c def_flow=1 def_flow_action=2'
p4='link_cfg=0 tcam_trap=0 phy_init=0 phy_poll=0 tx_delay_ms='+str(TX_DELAY)
p5='early_trace=1 early_trace_mode=1 early_trace_task=13 early_trace_wakeup_log=1 early_trace_wrap=1' if EARLY_EXTRA else ''
log('P137 params: TX_TEST=%d TX_DELAY=%d DIAG_MS=%d HOLD_MS=%d EARLY_EXTRA=%d'%(TX_TEST,TX_DELAY,DIAG_MS,HOLD_MS,EARLY_EXTRA))
send_chunk(b'\r'); time.sleep(0.3)
send_chunked("echo P137''RDY\r"); ok,dt=wait_for('P137RDY',6); log('shell ready ok=%s dt=%.1f'%(ok,dt))
if not ok:
    send_chunk(b'\x03'); time.sleep(0.3); send_chunked("echo P137''RDY2\r"); ok,dt=wait_for('P137RDY2',6); log('shell ready retry ok=%s'%ok)
idx0=len(data())
send_chunked("if ! lsmod | grep -q bcm_lport_phys; then insmod /lib/modules/6.18.69/bcm_lport_phys.ko; fi; echo P137''LPOK\r"); ok,dt=wait_for('P137LPOK',8,idx0); log('lport preload ok=%s dt=%.1f'%(ok,dt))
send_chunked("echo Y > /sys/module/printk/parameters/ignore_loglevel; echo 7 4 1 7 > /proc/sys/kernel/printk; echo P137''LOGOK\r"); ok,dt=wait_for('P137LOGOK',6); log('loglevel Y/7 ok=%s'%ok)
send_chunked("dmesg -c > /dev/null; echo P137''DMCLR\r"); ok,dt=wait_for('P137DMCLR',6); log('dmesg clear ok=%s'%ok)
shutil.copyfile(PS1_SRC,'/mnt/c/temp/m7-arp/p134_arp.ps1')
# host link watcher
lw_cmd="$o='"+LINKWATCH_WIN+"'; Remove-Item -Force $o -ErrorAction SilentlyContinue; for($i=0;$i -lt 55;$i++){ $a=Get-NetAdapter -InterfaceIndex 20 -ErrorAction SilentlyContinue; Add-Content -Path $o -Value ((Get-Date -Format 'HH:mm:ss.fff')+' status='+$a.Status+' speed='+$a.LinkSpeed); Start-Sleep -Milliseconds 1000 }"
lw=subprocess.Popen(['/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe','-NoProfile','-Command',lw_cmd],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
log('link watcher started pid=%d'%lw.pid)
cf=open(CAP_LOG,'wb')
ps=['/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe','-NoProfile','-ExecutionPolicy','Bypass','-File',PS1_WIN,'-CompId','0','-ArpCount','0','-IcmpCount','0','-HoldMs',str(HOLD_MS),'-V6Mcast','0','-Tag',TAG+'cap','-ReadyFile',RDY_WIN]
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
send_chunked("P1='"+p1+"'\r"); time.sleep(0.22)
send_chunked("P2='"+p2+"'\r"); time.sleep(0.22)
send_chunked("P3='"+p3+"'\r"); time.sleep(0.22)
send_chunked("P4='"+p4+"'\r"); time.sleep(0.22)
if p5:
    send_chunked("P5='"+p5+"'\r"); time.sleep(0.25)
    cmd="(insmod "+KO+" $P1 $P2 $P3 $P4 $P5; echo $? > /tmp/"+TAG+"_rc) > /tmp/"+TAG+"_insmod.log 2>&1 &\r"
else:
    cmd="(insmod "+KO+" $P1 $P2 $P3 $P4; echo $? > /tmp/"+TAG+"_rc) > /tmp/"+TAG+"_insmod.log 2>&1 &\r"
log('sending insmod at '+time.strftime('%H:%M:%S'))
idx_before=len(data()); t_ins=time.time()
send_chunked(cmd)
stage3=False; txdone=False; txstarted=False; lp=False; loaded=False; armed=False; dly=False
dl=t_ins+STAGE3_TIMEOUT
while time.time()<dl:
    time.sleep(0.12)
    s=data()[idx_before:]
    if not loaded and b'm3-2026-12-26-p137 loaded' in s:
        loaded=True; log('module loaded marker seen +%.2fs'%(time.time()-t_ins))
    if not armed and b'earlytrace ARMED' in s:
        armed=True; log('earlytrace ARMED seen +%.2fs'%(time.time()-t_ins))
    if not lp and b'LPORT bring-up done' in s:
        lp=True; log('LPORT bring-up done seen +%.2fs'%(time.time()-t_ins))
    if b'stage3 complete' in s:
        stage3=True; log('stage3 complete seen +%.2fs'%(time.time()-t_ins))
        break
if not stage3:
    log('ERROR stage3 complete NOT seen within %ds'%STAGE3_TIMEOUT)
    stop=True; th.join(timeout=2); open(INSMOD_LOG,'wb').write(bytes(buf)); sys.exit(3)
dl2=t_ins+TXDONE_TIMEOUT+STAGE3_TIMEOUT
while time.time()<dl2:
    time.sleep(0.12)
    s=data()[idx_before:]
    if not txstarted and b'tx_test: port=' in s:
        txstarted=True; log('tx_test start seen +%.2fs'%(time.time()-t_ins))
    if not txstarted and b'tx_delay' in s:
        log('tx_delay line seen +%.2fs'%(time.time()-t_ins))
    if b'earlytrace ARMED' in s and not armed:
        armed=True; log('earlytrace ARMED seen +%.2fs'%(time.time()-t_ins))
    if b'tx_test: done' in s:
        txdone=True; log('tx_test done seen +%.2fs'%(time.time()-t_ins)); break
if not txdone: log('WARN tx_test done NOT seen (txstarted=%s)'%txstarted)
time.sleep(2.0)
# quiet console before sysfs dump
quiet_ok=False
if QUIET:
    send_chunk(b'\x03'); time.sleep(0.4)
    for attempt in range(5):
        send_chunked(' '*120+'echo N > /sys/module/printk/parameters/ignore_loglevel\r'); time.sleep(0.45)
        send_chunked(' '*120+'echo 1 4 1 7 > /proc/sys/kernel/printk\r'); time.sleep(0.65)
        idx_q=len(data())
        send_chunked(' '*80+"echo P137''QCHK$(cat /sys/module/printk/parameters/ignore_loglevel)_$(cat /proc/sys/kernel/printk)\r"); time.sleep(0.65)
        s=data()[idx_q:]
        if b'P137QCHK' in s and b'N_1 4 1 7' in s:
            quiet_ok=True; log('quiet confirmed attempt=%d'%(attempt+1)); break
        send_chunk(b'\x03'); time.sleep(0.3)
    if not quiet_ok: log('quiet NOT confirmed')
idx_tr=len(data())
send_chunked("echo 1 > /sys/module/xrdp_m3_probe/parameters/rnr_trace_early_dump; echo P137''TRRC=$?\r")
ok,dt=wait_for('P137TRRC=',20,idx_tr); log('early dump trigger ok=%s dt=%.2f'%(ok,dt))
time.sleep(2.0)
idx_dg=len(data())
send_chunked("echo 1 > /sys/module/xrdp_m3_probe/parameters/diag_dump; echo P137''DGOK\r")
ok,dt=wait_for('P137DGOK',8,idx_dg); log('diag_dump ok=%s dt=%.2f'%(ok,dt))
time.sleep(2.0)
idx_dm=len(data())
send_chunked("dmesg -c > /tmp/"+TAG+"_dmesg.txt; echo P137''DMSAVED $(wc -c < /tmp/"+TAG+"_dmesg.txt)\r")
ok,dt=wait_for('P137DMSAVED',8,idx_dm); log('dmesg saved ok=%s dt=%.2f'%(ok,dt))
idx_cat=len(data())
send_chunked("echo P137''DMESG_BEGIN; cat /tmp/"+TAG+"_dmesg.txt; echo P137''DMESG_END\r")
t0=time.time()
while time.time()-t0<25:
    time.sleep(0.2)
    if data()[idx_cat:].count(b'P137DMESG_END')>=1: break
dm=slice_between(data()[idx_cat:], b'P137DMESG_BEGIN', b'P137DMESG_END')
if dm: open(DMESG_LOG,'wb').write(dm); log('dmesg dump bytes=%d saved=%s'%(len(dm),DMESG_LOG))
else: log('WARN dmesg dump slice empty')
# final state before capture ends
idx_fs=len(data())
send_chunked("echo P137''FS_BEGIN; cat /tmp/"+TAG+"_rc 2>/dev/null; cat /proc/interrupts | grep -E 'xrdp|36:|39:|40:|52:|53:|54:'; cat /proc/uptime; echo P137''FS_END\r")
t0=time.time()
while time.time()-t0<8:
    time.sleep(0.15)
    if data()[idx_fs:].count(b'P137FS_END')>=1: break
fs=slice_between(data()[idx_fs:], b'P137FS_BEGIN', b'P137FS_END')
if fs: open(f'{BASE}/{TAG}-final-state.txt','wb').write(fs); log('final state saved bytes=%d'%len(fs))
log('waiting capture to finish')
try:
    rc=cap.wait(timeout=CAP_WAIT); log('capture done rc='+str(rc))
except Exception as e:
    log('capture wait err='+str(e)); cap.kill()
cf.close(); time.sleep(0.5)
try:
    lw.wait(timeout=5)
except Exception:
    lw.kill()
if os.path.exists(LINKWATCH_UNIX):
    shutil.copyfile(LINKWATCH_UNIX, f'{BASE}/{TAG}-link-watch.txt'); log('link watch saved')
cands=sorted(glob.glob('/mnt/c/temp/m7-arp/'+TAG+'cap-*-report.txt'), key=os.path.getmtime)
if cands:
    rep=cands[-1]; shutil.copyfile(rep, f'{BASE}/{TAG}-cap-report.txt')
    utf=rep[:-len('-report.txt')]+'.utf8.txt'; etl=rep[:-len('-report.txt')]+'.etl'
    if os.path.exists(utf): shutil.copyfile(utf, f'{BASE}/{TAG}-cap-pktmon-utf8.txt')
    if os.path.exists(etl): shutil.copyfile(etl, f'{BASE}/{TAG}-cap.etl')
    log('copied capture report='+rep)
else: log('no capture report found')
stop=True; th.join(timeout=2)
allb=bytes(buf); open(INSMOD_LOG,'wb').write(allb)
kok=[]
for key in (b'stage3 complete',b'RX#',b'auto-reply',b'tx_delay',b'tx_test: done',b'earlytrace',b'P137TRRC',b'P137DGOK',b'P137DMSAVED',b'COPYSTATE'):
    n=allb.count(key)
    if n: kok.append(key.decode(errors='replace')+'='+str(n))
log('console key counts: '+', '.join(kok))
log('saved console bytes='+str(len(allb)))
log('DONE')
