#!/usr/bin/env python3
# p134: cold boot separately; this runner ensures host traffic is sent ONLY AFTER trace is armed.
# TRACE_MODE=after : early trace auto-armed at insmod; wait ARM_CONFIRM_PATTERN, start pktmon+ARP, sleep TRACE_DELAY_MS, sysfs dump.
# TRACE_MODE=before: reuse rnr_trace_run (sleep ms then dump); pktmon starts, trace trigger sent, ARP go immediately, ARP inside trace window.
import os, time, threading, subprocess, sys, glob, shutil, re
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
BASE='/home/enthlinn/BGW320/port/owrt-test/logs'
TAG=os.environ.get('TAG','p134b')
KO=os.environ.get('KO','/lib/modules/6.18.69/xrdp_m3_probe.ko')
TRACE_PARAMS=os.environ.get('P134_TRACE_PARAMS','')
TRACE_MODE=os.environ.get('TRACE_MODE','after')  # after | before
TRACE_DELAY_MS=int(os.environ.get('TRACE_DELAY_MS','1000'))
TRACE_SYSFS=os.environ.get('TRACE_SYSFS','rnr_trace_early_dump')
TRACE_VAL=os.environ.get('TRACE_VAL','1')
ARM_CONFIRM_PATTERN=os.environ.get('ARM_CONFIRM_PATTERN','earlytrace ARMED')
TRACE_DONE_PATTERN=os.environ.get('TRACE_DONE_PATTERN','earlytrace dump done')
TRACE_DUMP_CMD=os.environ.get('TRACE_DUMP_CMD','')
TRACE_TRIGGER_TIMEOUT=int(os.environ.get('TRACE_TRIGGER_TIMEOUT','20'))
ARP_COUNT=int(os.environ.get('ARP_COUNT','24'))
ICMP_COUNT=int(os.environ.get('ICMP_COUNT','3'))
HOLD_MS=int(os.environ.get('HOLD_MS','12000'))
TX_TEST=int(os.environ.get('TX_TEST','0'))
V6_MCAST=int(os.environ.get('V6_MCAST','0'))
DIAG_DUMP=int(os.environ.get('DIAG_DUMP','1'))
QUIET=int(os.environ.get('QUIET','1'))
STAGE3_TIMEOUT=int(os.environ.get('STAGE3_TIMEOUT','150'))
CAP_WAIT=int(os.environ.get('CAP_WAIT','45'))
INSMOD_LOG=f'{BASE}/{TAG}-insmod-console.txt'
RUN_LOG=f'{BASE}/{TAG}-run-console.txt'
CAP_LOG=f'{BASE}/{TAG}-capture-console.txt'
DMESG_LOG=f'{BASE}/{TAG}-dmesg.txt'
PS1_WIN='C:\\temp\\m7-arp\\p134_arp.ps1'
RDY_WIN='C:\\temp\\m7-arp\\p134cap.ready'; GO_WIN='C:\\temp\\m7-arp\\p134cap.go'
RDY_UNIX='/mnt/c/temp/m7-arp/p134cap.ready'; GO_UNIX='/mnt/c/temp/m7-arp/p134cap.go'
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
def wait_pattern(pat, timeout, start_idx=0):
    t0=time.time(); rx=re.compile(pat.encode())
    while time.time()-t0<timeout:
        if rx.search(data()[start_idx:]): return True, time.time()-t0
        time.sleep(0.12)
    return False, time.time()-t0
def slice_between(b, begin, end):
    i=b.rfind(begin)
    if i<0: return b''
    j=b.rfind(end)
    if j<0 or j<=i: return b''
    return b[i+len(begin):j]
open(INSMOD_LOG,'wb').close(); open(RUN_LOG,'w').close()
for p in (CAP_LOG,DMESG_LOG,RDY_UNIX,GO_UNIX):
    if os.path.exists(p): os.remove(p)
th=threading.Thread(target=collector,daemon=True); th.start()
p1='stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 dump_limit=16 max_pkts=64 diag=0 recycle_rings=1'
p2='feed_entries=16384 ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 diag_ms=0 tx_port=1 tx_test='+str(TX_TEST)+' tx_gap_ms=500'
p3='tx_auto_reply=1 board_ip=192.168.1.77 host_ip=192.168.1.100 src_mac=20:78:52:c9:7d:3c def_flow=1 def_flow_action=2'
p4='link_cfg=0 tcam_trap=0 phy_init=0 phy_poll=0'
params=' '.join([x for x in [p1,p2,p3,p4,TRACE_PARAMS] if x])
log('P134 TRACE_MODE='+TRACE_MODE+' TRACE_SYSFS='+TRACE_SYSFS+' TRACE_VAL='+TRACE_VAL+' TRACE_DELAY_MS='+str(TRACE_DELAY_MS))
log('P134 params='+params)
send_chunk(b'\r'); time.sleep(0.3)
send_chunked("if ! lsmod | grep -q bcm_lport_phys; then insmod /lib/modules/6.18.69/bcm_lport_phys.ko; fi; echo P134''LPOK\r")
ok,dt=wait_for('P134LPOK',8); log('lport preload ok=%s dt=%.1f'%(ok,dt))
send_chunked("echo Y > /sys/module/printk/parameters/ignore_loglevel; echo 7 4 1 7 > /proc/sys/kernel/printk; echo P134''LOGOK\r")
ok,dt=wait_for('P134LOGOK',6); log('loglevel 7/Y ok=%s dt=%.1f'%(ok,dt))
send_chunked("dmesg -c > /dev/null; echo P134''DMCLR\r")
ok,dt=wait_for('P134DMCLR',6); log('dmesg clear ok=%s'%ok)
send_chunked("P1='"+p1+"'\r"); time.sleep(0.22)
send_chunked("P2='"+p2+"'\r"); time.sleep(0.22)
send_chunked("P3='"+p3+"'\r"); time.sleep(0.22)
send_chunked("P4='"+p4+"'\r"); time.sleep(0.22)
if TRACE_PARAMS:
    send_chunked("P5='"+TRACE_PARAMS+"'\r"); time.sleep(0.25)
    cmd='(insmod '+KO+' $P1 $P2 $P3 $P4 $P5; echo $? > /tmp/'+TAG+'_rc) > /tmp/'+TAG+'_insmod.log 2>&1 &\r'
else:
    cmd='(insmod '+KO+' $P1 $P2 $P3 $P4; echo $? > /tmp/'+TAG+'_rc) > /tmp/'+TAG+'_insmod.log 2>&1 &\r'
log('sending insmod at '+time.strftime('%H:%M:%S'))
idx_before=len(data())
send_chunked(cmd)
t_ins=time.time(); stage3=False; lp=False; loaded=False
dl=t_ins+STAGE3_TIMEOUT
while time.time()<dl:
    time.sleep(0.12)
    s=data()[idx_before:]
    if not loaded and b'loaded' in s:
        loaded=True; log('module loaded marker seen +%.2fs'%(time.time()-t_ins))
    if not lp and b'LPORT bring-up done' in s:
        lp=True; log('LPORT bring-up done seen +%.2fs'%(time.time()-t_ins))
    if (b'stage3 complete' in s) and ((b'RX ready + LPORT bring-up OK' in s) or (b'LPORT bring-up done' in s)):
        stage3=True; log('stage3 complete (RX ready + LPORT bring-up OK) seen +%.2fs'%(time.time()-t_ins)); break
if not stage3:
    log('ERROR stage3 complete NOT seen within %ds; aborting traffic/trace'%STAGE3_TIMEOUT)
    stop=True; th.join(timeout=2); open(INSMOD_LOG,'wb').write(bytes(buf)); sys.exit(2)
if TRACE_MODE=='after':
    arm_s=data()[idx_before:]
    hook_ok=b'post-enable hook entered' in arm_s
    armed_ok=True
    if ARM_CONFIRM_PATTERN:
        ok,dt=wait_pattern(ARM_CONFIRM_PATTERN,5,idx_before)
        armed_ok=ok
        log('early arm confirm pattern %r ok=%s dt=%.2f'%(ARM_CONFIRM_PATTERN,ok,dt))
    log('early arm check hook=%s armed=%s'%(hook_ok,armed_ok))
    if (not armed_ok) or (not hook_ok):
        log('ERROR early trace not armed (hook=%s armed=%s); aborting before traffic/trace'%(hook_ok,armed_ok))
        stop=True; th.join(timeout=2); open(INSMOD_LOG,'wb').write(bytes(buf)); sys.exit(3)
shutil.copyfile('/home/enthlinn/BGW320/port/owrt-test/p134_arp.ps1', '/mnt/c/temp/m7-arp/p134_arp.ps1')
for p in (RDY_UNIX,GO_UNIX):
    if os.path.exists(p): os.remove(p)
ps=['/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe','-NoProfile','-ExecutionPolicy','Bypass','-File',PS1_WIN,'-CompId','0','-ArpCount',str(ARP_COUNT),'-IcmpCount',str(ICMP_COUNT),'-HoldMs',str(HOLD_MS),'-V6Mcast',str(V6_MCAST),'-Tag',TAG+'cap']
if TRACE_MODE=='before':
    ps += ['-ReadyFile',RDY_WIN,'-GoFile',GO_WIN]
cf=open(CAP_LOG,'wb')
t_cap=time.time()
cap=subprocess.Popen(ps,stdout=cf,stderr=subprocess.STDOUT)
log('capture script started pid=%d (mode=%s)'%(cap.pid,TRACE_MODE))
def trigger_cmd(bg=False):
    base="echo "+TRACE_VAL+" > /sys/module/xrdp_m3_probe/parameters/"+TRACE_SYSFS+"; echo P134''TRRC=$?"
    return ('('+base+') &') if bg else base
if TRACE_MODE=='before':
    t0=time.time(); ready=False
    while time.time()-t0<12:
        if os.path.exists(RDY_UNIX): ready=True; break
        if b'P134_PKTMON_STARTED' in data(): ready=True; break
        time.sleep(0.05)
    log('pktmon ready (before mode)=%s wait=%.2fs'%(ready,time.time()-t0))
    idx_tr=len(data()); tr_cmd=trigger_cmd(bg=True)+'\r'
    log('trace trigger (background, before ARP): '+tr_cmd.strip())
    send_chunked(tr_cmd); time.sleep(0.12)
    with open(GO_UNIX+'.tmp','wb') as g: g.write(b'go')
    os.replace(GO_UNIX+'.tmp',GO_UNIX)
    log('ARP go signal written at +%.2fs after trigger'%(time.time()-t_cap))
    ok,dt=wait_for('P134TRRC=',TRACE_TRIGGER_TIMEOUT,idx_tr); log('trace trigger marker ok=%s dt=%.2f (ARP already running)'%(ok,dt))
else:
    log('ARP started immediately after stage3 (early trace armed); ARP_COUNT=%d ICMP=%d HOLD_MS=%d'%(ARP_COUNT,ICMP_COUNT,HOLD_MS))
    delay=max(0,TRACE_DELAY_MS-(time.time()-t_cap)*1000)/1000.0
    log('waiting %.2fs before sysfs trace dump'%delay); time.sleep(delay)
    idx_tr=len(data()); tr_cmd=trigger_cmd(bg=False)+'\r'
    log('trace sysfs dump trigger: '+tr_cmd.strip())
    t_tr=time.time(); send_chunked(tr_cmd)
    ok,dt=wait_for('P134TRRC=',TRACE_TRIGGER_TIMEOUT,idx_tr); log('trace dump marker ok=%s dt=%.2f'%(ok,dt))
if TRACE_DONE_PATTERN:
    ok,dt=wait_pattern(TRACE_DONE_PATTERN,10,idx_tr); log('trace done pattern %r ok=%s dt=%.2f'%(TRACE_DONE_PATTERN,ok,dt))
if TRACE_DUMP_CMD:
    idx_extra=len(data()); log('TRACE_DUMP_CMD='+TRACE_DUMP_CMD)
    send_chunked(TRACE_DUMP_CMD+"; echo P134''XOK\r"); ok,dt=wait_for('P134XOK',10,idx_extra); log('extra dump cmd ok=%s dt=%.2f'%(ok,dt))
time.sleep(1.0)
if DIAG_DUMP:
    idx_dg=len(data()); send_chunked("echo 1 > /sys/module/xrdp_m3_probe/parameters/diag_dump; echo P134''DGOK\r")
    ok,dt=wait_for('P134DGOK',8,idx_dg); log('diag_dump ok=%s dt=%.2f'%(ok,dt))
    time.sleep(2.0)
idx_dm=len(data())
send_chunked("dmesg -c > /tmp/"+TAG+"_dmesg.txt; echo P134''DMSAVED $(wc -c < /tmp/"+TAG+"_dmesg.txt)\r")
ok,dt=wait_for('P134DMSAVED',8,idx_dm); log('dmesg saved ok=%s dt=%.2f'%(ok,dt))
idx_cat=len(data())
send_chunked("echo P134''DMESG_BEGIN; cat /tmp/"+TAG+"_dmesg.txt; echo P134''DMESG_END\r")
t0=time.time()
while time.time()-t0<20:
    time.sleep(0.2)
    if data()[idx_cat:].count(b'P134DMESG_END')>=1: break
dm=slice_between(data()[idx_cat:], b'P134DMESG_BEGIN', b'P134DMESG_END')
if dm: open(DMESG_LOG,'wb').write(dm); log('dmesg dump bytes=%d saved=%s'%(len(dm),DMESG_LOG))
else: log('WARN dmesg dump slice empty')
log('waiting capture to finish')
try:
    rc=cap.wait(timeout=CAP_WAIT); log('capture done rc='+str(rc))
except Exception as e:
    log('capture wait err='+str(e)); cap.kill()
cf.close(); time.sleep(0.5)
if QUIET:
    send_chunk(b'\x03'); time.sleep(0.4)
    quiet_ok=False
    for attempt in range(4):
        send_chunked(' '*120+'echo N > /sys/module/printk/parameters/ignore_loglevel\r'); time.sleep(0.45)
        send_chunked(' '*120+'echo 1 4 1 7 > /proc/sys/kernel/printk\r'); time.sleep(0.65)
        send_chunked(' '*80+'echo QUIETCHK$(cat /sys/module/printk/parameters/ignore_loglevel)_$(cat /proc/sys/kernel/printk)\r'); time.sleep(0.65)
        s=data()
        if b'QUIETCHK' in s and b'N_1 4 1 7' in s[-30000:]:
            log('quiet confirmed attempt='+str(attempt+1)); quiet_ok=True; break
        send_chunk(b'\x03'); time.sleep(0.3)
    if not quiet_ok: log('quiet NOT confirmed')
cands=sorted(glob.glob('/mnt/c/temp/m7-arp/'+TAG+'cap-*-report.txt'), key=os.path.getmtime)
if cands:
    rep=cands[-1]; shutil.copyfile(rep, f'{BASE}/{TAG}-cap-report.txt')
    utf=rep[:-len('-report.txt')]+'.utf8.txt'
    etl=rep[:-len('-report.txt')]+'.etl'
    if os.path.exists(utf): shutil.copyfile(utf, f'{BASE}/{TAG}-cap-pktmon-utf8.txt')
    if os.path.exists(etl): shutil.copyfile(etl, f'{BASE}/{TAG}-cap.etl')
    log('copied capture report='+rep)
else: log('no capture report found')
stop=True; th.join(timeout=2)
allb=bytes(buf); open(INSMOD_LOG,'wb').write(allb)
kok=[]
for key in (b'stage3 complete',b'RX#',b'auto-reply',b'tx_test: done',b'trace',b'early',b'credit',b'q268',b'P134TRRC',b'P134DGOK',b'P134DMSAVED'):
    n=allb.count(key)
    if n: kok.append(key.decode(errors='replace')+'='+str(n))
log('console key counts: '+', '.join(kok))
log('saved console bytes='+str(len(allb)))
log('DONE')
