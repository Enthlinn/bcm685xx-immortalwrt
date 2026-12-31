#!/usr/bin/env python3
# p194: DP4-TX/RX runtime verification image (base p190 + p194 xrdp_m3_probe.ko).
#   p194 = p192 TX/FPM code + p194 RX ISR end-clear race fix (RXQ0/ring34)
#          + BBH diagnostic index mapping fix (lport0<->block4, lport4<->block0)
#          + safe tx_test defaults (per-lport MAC, board_ip=.77, tx_board_ip/tx_src_mac)
#          + early short loaded marker; overlay recycle_rings=1 ring34=0 feed_entries=2048.
#   - debugfs hook /sys/kernel/debug/xrdp_m3/m9_tx_test (write, netdev_mode=1)
#   - read-only /sys/kernel/debug/xrdp_m3/m9_tx_fpm (FPM pool1/2/WTMK/sw counters)
#   - per-port TX error counters + FPM alloc/free counters + TX-frame spinlock
#   - p191 bcm_lport_phys.ko kept (base p190)
# Derived from p189_run.py (netdev port0 generalization); p189/p191 files untouched.
#
# Env vars (all p189 ones kept: GO_AFTER_LPORT, P2_EXTRA, P5_OVERRIDE, HOLD_MS, ...):
#   P1A=1            : switch P5 to P1A mode (netdev_mode=0, port0 tx_test=8), p191 baseline
#   P5_OVERRIDE=...  : overrides P5 verbatim
#   DBG_TX_CMD='1 10 60' : optional: echo this to m9_tx_test after stage3 complete
#                        (format: port [count [len [batches]]], netdev_mode=1 only).
#                        Empty default = skip injection (pure p191-regression).
#   DBG_FPM_READ=1   : read m9_tx_fpm before/after injection into
#                      logs/<TAG>-fpm-before.txt and logs/<TAG>-fpm-after.txt
#                      (default 1; set 0 to skip).
#
# Default P5 (p194 netdev: p190 overlay + recycle_rings=1 ring34=0 feed_entries=2048):
#   stage=3 enable_writes=1 lport_ports=0x13 nd_lport_mask=0x13 phy_init=1 phy_poll=60
#   phy_poll_interval_ms=100 phy_wait_ms=30000 link_cfg=1 tcam_trap=2 tcam_post_lport=1
#   context_cfg=1 def_flow=1 def_flow_action=2 netdev_mode=1 tx_test=0 tx_auto_reply=0
#   diag=1 diag_ms=0
# Example DP4 injection (after stage3): DBG_TX_CMD='1 10 60' python3 p194_run.py
#   then dmesg shows 'dbg_tx_test result:' + sw/bbh_tx/fpm lines; unload shows tx exit stats.
# NOTE: debugfs write requires netdev_mode=1 stage3 complete; P1A=1 mode will log refusal.
import os, time, threading, subprocess, sys, glob, shutil
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
BASE='/home/enthlinn/BGW320/port/owrt-test/logs'
TAG=os.environ.get('TAG','p194')
KO=os.environ.get('KO','/lib/modules/6.18.69/xrdp_m3_probe.ko')
DIAG_MS=int(os.environ.get('DIAG_MS','2000'))
HOLD_MS=int(os.environ.get('HOLD_MS','46000'))
STAGE3_TIMEOUT=int(os.environ.get('STAGE3_TIMEOUT','150'))
CAP_WAIT=int(os.environ.get('CAP_WAIT','80'))
ARP_COUNT=int(os.environ.get('ARP_COUNT','20'))
ARP_GAP_MS=int(os.environ.get('ARP_GAP_MS','1000'))
ICMP_COUNT=int(os.environ.get('ICMP_COUNT','5'))
HW_DUMP_SYSFS=os.environ.get('HW_DUMP_SYSFS','p139_dump')
FEED_ENTRIES=int(os.environ.get('FEED_ENTRIES','2048'))
IFINDEX=int(os.environ.get('IFINDEX','20'))
SOURCE_IP=os.environ.get('SOURCE_IP','192.168.1.100')
TARGET_IP=os.environ.get('TARGET_IP','192.168.1.77')
BOARD_MAC=os.environ.get('BOARD_MAC','20-78-52-C9-7D-3C')
HOST_MAC=os.environ.get('HOST_MAC','00-E0-1A-5C-24-A6')
DUMP_DELAY=float(os.environ.get('DUMP_DELAY','15.0'))
DUMP_WAIT=float(os.environ.get('DUMP_WAIT','2.0'))
QUIET=int(os.environ.get('QUIET','1'))
GO_AFTER_LPORT=int(os.environ.get('GO_AFTER_LPORT','0'))
DBG_TX_CMD=os.environ.get('DBG_TX_CMD','')
DBG_FPM_READ=int(os.environ.get('DBG_FPM_READ','1'))
P2_EXTRA=os.environ.get('P2_EXTRA','max_pkts=0')
LOADED_MARKER=os.environ.get('LOADED_MARKER','m3-2026-12-31-p194 loaded')
INSMOD_LOG=f'{BASE}/{TAG}-insmod-console.txt'
RUN_LOG=f'{BASE}/{TAG}-run-console.txt'
CAP_LOG=f'{BASE}/{TAG}-capture-console.txt'
DMESG_LOG=f'{BASE}/{TAG}-dmesg.txt'
PS1_SRC='/home/enthlinn/BGW320/port/owrt-test/p188_arp.ps1'
PS1_WIN='C:\\temp\\m7-arp\\p188_arp.ps1'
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
p1='stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 dump_limit=32 max_pkts=64 diag=1 recycle_rings=1'
p2='feed_entries='+str(FEED_ENTRIES)+' ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 diag_ms='+str(DIAG_MS)+' tx_port=1 tx_test=8 tx_delay_ms=10000 tx_auto_reply=1'
if P2_EXTRA.strip(): p2=p2+' '+P2_EXTRA.strip()
p3='src_mac=20:78:52:c9:7d:3c board_ip=192.168.1.77 host_ip=192.168.1.100 early_trace=1 early_trace_mode=1 early_trace_task=13 early_trace_wakeup_log=1 early_trace_wrap=1'
p4='tcam_trap=2 tcam_post_lport=1 context_cfg=1 def_flow=1 def_flow_action=2'
p5_netdev='stage=3 enable_writes=1 lport_ports=0x13 nd_lport_mask=0x13 phy_init=1 phy_poll=60 phy_poll_interval_ms=100 phy_wait_ms=30000 link_cfg=1 tcam_trap=2 tcam_post_lport=1 context_cfg=1 def_flow=1 def_flow_action=2 netdev_mode=1 tx_test=0 tx_auto_reply=0 diag=1 diag_ms=0 recycle_rings=1 ring34=0 feed_entries=2048'
p5_p1a='stage=3 enable_writes=1 lport_ports=0x13 nd_lport_mask=0x13 phy_init=1 phy_poll=60 phy_poll_interval_ms=100 phy_wait_ms=30000 link_cfg=1 tcam_trap=2 tcam_post_lport=1 context_cfg=1 def_flow=1 def_flow_action=2 netdev_mode=0 tx_port=0 tx_test=8 tx_delay_ms=10000 tx_auto_reply=1 src_mac=20:78:52:c9:7d:37 board_ip=192.168.1.77 host_ip=192.168.1.100 diag=1 diag_ms=0'
P1A=int(os.environ.get('P1A','0'))
if os.environ.get('P5_OVERRIDE'):
    p5=os.environ['P5_OVERRIDE']
elif P1A:
    p5=p5_p1a
else:
    p5=p5_netdev
log('P1A='+str(P1A)+' P5='+p5)
log('P2_EXTRA='+repr(P2_EXTRA)+' GO_AFTER_LPORT='+str(GO_AFTER_LPORT))
log('P194 P2='+p2)
log('P194 params: HOLD_MS=%d ARP=%d/%dms ICMP=%d FEED_ENTRIES=%d HW_DUMP_SYSFS=%s (see effective P5 above for tx_test/netdev_mode)'%(HOLD_MS,ARP_COUNT,ARP_GAP_MS,ICMP_COUNT,FEED_ENTRIES,HW_DUMP_SYSFS))
send_chunk(b'\r'); time.sleep(0.3)
send_chunked('echo P194""RDY\r'); ok,dt=wait_for('P194RDY',8); log('shell ready ok=%s dt=%.1f'%(ok,dt))
if not ok:
    send_chunk(b'\x03'); time.sleep(0.3); send_chunked('echo P194""RDY2\r'); ok,dt=wait_for('P194RDY2',8); log('shell ready retry ok=%s'%ok)
idx0=len(data())
send_chunked('if ! lsmod | grep -q bcm_lport_phys; then insmod /lib/modules/6.18.69/bcm_lport_phys.ko; fi; echo P194""LPOK\r'); ok,dt=wait_for('P194LPOK',8,idx0); log('lport preload ok=%s dt=%.1f'%(ok,dt))
send_chunked('echo Y > /sys/module/printk/parameters/ignore_loglevel; echo 7 4 1 7 > /proc/sys/kernel/printk; echo P194""LOGOK\r'); ok,dt=wait_for('P194LOGOK',6); log('loglevel Y/7 ok=%s'%ok)
send_chunked('dmesg -c > /dev/null; echo P194""DMCLR\r'); ok,dt=wait_for('P194DMCLR',6); log('dmesg clear ok=%s'%ok)
shutil.copyfile(PS1_SRC,'/mnt/c/temp/m7-arp/p188_arp.ps1')
GO_WAIT_MS=(STAGE3_TIMEOUT+10)*1000 if GO_AFTER_LPORT else 15000
cf=open(CAP_LOG,'wb')
ps=['/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe','-NoProfile','-ExecutionPolicy','Bypass','-File',PS1_WIN,'-CompId','0','-IfIndex',str(IFINDEX),'-SourceIp',SOURCE_IP,'-TargetIp',TARGET_IP,'-BoardMac',BOARD_MAC,'-HostMac',HOST_MAC,'-ArpCount',str(ARP_COUNT),'-BurstMs',str(ARP_GAP_MS),'-IcmpCount',str(ICMP_COUNT),'-HoldMs',str(HOLD_MS),'-GoWaitMs',str(GO_WAIT_MS),'-V6Mcast','0','-Tag',TAG+'cap','-ReadyFile',RDY_WIN,'-GoFile',GO_WIN]
cap=subprocess.Popen(ps,stdout=cf,stderr=subprocess.STDOUT)
log('capture script started pid=%d HoldMs=%d GoWaitMs=%d'%(cap.pid,HOLD_MS,GO_WAIT_MS))
ready=False; t0=time.time()
while time.time()-t0<15:
    if os.path.exists(RDY_UNIX): ready=True; break
    time.sleep(0.05)
log('pktmon ready=%s wait=%.2fs'%(ready,time.time()-t0))
if not ready:
    log('ERROR pktmon ready file not seen; aborting')
    cap.kill(); stop=True; th.join(timeout=2); sys.exit(2)
go_written=False
if GO_AFTER_LPORT:
    log('GO deferred until stage3 complete (GO_AFTER_LPORT=1)')
else:
    # start host traffic immediately (before insmod)
    open(GO_UNIX,'w').write('go')
    go_written=True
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
    if not loaded and LOADED_MARKER.encode() in s:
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
    if GO_AFTER_LPORT and not go_written:
        open(GO_UNIX,'w').write('go'); go_written=True
        log('GO written on stage3 timeout at '+time.strftime('%H:%M:%S'))
    stop=True; th.join(timeout=2); open(INSMOD_LOG,'wb').write(bytes(buf)); sys.exit(3)
if GO_AFTER_LPORT and not go_written:
    open(GO_UNIX,'w').write('go'); go_written=True
    log('GO written post-LPORT (+%.2fs) at %s'%(time.time()-t_ins,time.strftime('%H:%M:%S')))
if not armed: log('WARN earlytrace ARMED not seen')
# p194 DP4: debugfs FPM snapshot and optional injection after stage3 complete
def p194_read_fpm(dst):
    idx_f=len(data())
    send_chunked('echo P194FPM_BEGIN; cat /sys/kernel/debug/xrdp_m3/m9_tx_fpm 2>&1; echo P194FPM_END\r')
    okf,dtf=wait_for('P194FPM_END',8,idx_f)
    fb=slice_between(data()[idx_f:],b'P194FPM_BEGIN',b'P194FPM_END')
    if fb:
        open(dst,'wb').write(fb); log('fpm snapshot ok=%s bytes=%d saved=%s'%(okf,len(fb),dst))
    else:
        log('WARN fpm snapshot empty ok=%s'%okf)
if DBG_FPM_READ:
    p194_read_fpm(f'{BASE}/{TAG}-fpm-before.txt')
if DBG_TX_CMD.strip():
    idx_dt=len(data())
    send_chunked("echo '"+DBG_TX_CMD.strip()+"' > /sys/kernel/debug/xrdp_m3/m9_tx_test; echo P194DBGTX=$?\r")
    okt,dtt=wait_for('P194DBGTX=',10,idx_dt); time.sleep(1.5)
    log('debugfs tx_test cmd=%r done ok=%s dt=%.2fs'%(DBG_TX_CMD.strip(),okt,dtt))
    if DBG_FPM_READ:
        p194_read_fpm(f'{BASE}/{TAG}-fpm-after.txt')
else:
    log('DBG_TX_CMD empty: skipping debugfs injection (set DBG_TX_CMD=\'1 10 60\')')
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
        send_chunked(' '*80+'echo P194""QCHK$(cat /sys/module/printk/parameters/ignore_loglevel)_$(cat /proc/sys/kernel/printk)\r'); time.sleep(0.75)
        s=data()[idx_q:]
        if b'P194QCHK' in s and b'N_1 4 1 7' in s:
            quiet_ok=True; log('quiet confirmed attempt=%d'%(attempt+1)); break
        send_chunk(b'\x03'); time.sleep(0.3)
    if not quiet_ok: log('quiet NOT confirmed')
idx_dc=len(data()); send_chunked('dmesg -c > /tmp/'+TAG+'_predump.raw; echo P194""DCCLR\r'); ok,dt=wait_for('P194DCCLR',8,idx_dc); log('pre-dump dmesg cleared ok=%s'%ok)
# p139_dump
idx_hw=len(data())
send_chunked('echo 1 > /sys/module/xrdp_m3_probe/parameters/'+HW_DUMP_SYSFS+'; echo P194""HWDONE=$?\r')
ok,dt=wait_for('P194HWDONE=',15,idx_hw); log('HW dump sysfs=%s trigger ok=%s dt=%.2f'%(HW_DUMP_SYSFS,ok,dt))
time.sleep(DUMP_WAIT)
# early trace dump
idx_tr=len(data())
send_chunked('echo 1 > /sys/module/xrdp_m3_probe/parameters/rnr_trace_early_dump; echo P194""TRRC=$?\r')
ok,dt=wait_for('P194TRRC=',20,idx_tr); log('early trace dump trigger ok=%s dt=%.2f'%(ok,dt))
okd,dt2=wait_for('earlytrace dump done',8,idx_tr); log('earlytrace dump done seen=%s dt=%.2f'%(okd,dt2))
time.sleep(2.0)
# save dmesg
idx_dm=len(data())
send_chunked('dmesg -c > /tmp/'+TAG+'_dmesg.txt; echo P194""DMSAVED $(wc -c < /tmp/'+TAG+'_dmesg.txt)\r')
ok,dt=wait_for('P194DMSAVED',10,idx_dm); log('dmesg saved ok=%s dt=%.2f'%(ok,dt))
idx_cat=len(data())
send_chunked('echo P194""DM_BEGIN; cat /tmp/'+TAG+'_dmesg.txt; echo P194""DM_END\r')
t0=time.time()
while time.time()-t0<60:
    time.sleep(0.2)
    if b'P194DM_END' in data()[idx_cat:]: break
dm=slice_between(data()[idx_cat:], b'P194DM_BEGIN', b'P194DM_END')
if dm: open(DMESG_LOG,'wb').write(dm); log('dmesg dump bytes=%d saved=%s'%(len(dm),DMESG_LOG))
else: log('WARN dmesg dump slice empty')
# final state
idx_fs=len(data())
send_chunked('echo P194""FS_BEGIN; echo RC=$(cat /tmp/'+TAG+'_rc 2>/dev/null); cat /proc/interrupts | grep -E "xrdp|36:|39:|40:|52:|53:|54:"; cat /proc/uptime; echo P194""FS_END\r')
t0=time.time()
while time.time()-t0<8:
    time.sleep(0.15)
    if b'P194FS_END' in data()[idx_fs:]: break
fs=slice_between(data()[idx_fs:], b'P194FS_BEGIN', b'P194FS_END')
if fs: open(f'{BASE}/{TAG}-final-state.txt','wb').write(fs); log('final state saved bytes=%d'%len(fs))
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
stop=True; th.join(timeout=2)
allb=bytes(buf); open(INSMOD_LOG,'wb').write(allb)
kok=[]
for key in (b'stage3 complete',b'RX#',b'earlytrace',b'P194',b'P139',b'tx_test',b'bbh_tx',b'COPYSTATE',b'LPORT bring-up done',b'dp3b loaded',b'loaded',b'm3-2026-12-31-p194 loaded',b'ARL add:',b'ARL del:',b'netdev:',b'm3lan',b'xrdp_m3: tx: ready port=0',b'auto-reply sent',b'EGPHY port=0',b'mac_dev_add(LPORT=2, port=0',b'LPORT QEGPHY',b'netdev: ready',b'netdev: mac',b'netdev: open',b'tx: netdev setup',b'dbg_tx_test',b'm9_tx_fpm',b'debugfs:',b'tx exit',b'P194FPM',b'P194DBGTX'):
    n=allb.count(key)
    if n: kok.append(key.decode(errors='replace')+'='+str(n))
log('console key counts: '+', '.join(kok))
log('saved console bytes='+str(len(allb)))
log('DONE')
