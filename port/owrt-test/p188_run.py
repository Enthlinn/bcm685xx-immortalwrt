#!/usr/bin/env python3
# p188: DP3b steady-state DA/FWD path -- multi-entry static ARL (arl_add_extra CSV),
# multicast/broadcast DA entries (arl_mcast_fwd=1), optional arl_del_mac.
# Derived from p179_run.py / p171_run.py; default P1 and P5 are identical to p155/p171/p152.
# p188 fixes the two DP3b CSV parsers (arl_add_extra / arl_del_mac) and adds independent
# "dp3b loaded ..." pr_info. Only additive: base P2 now appends P2_EXTRA (default max_pkts=0).
# Source: xrdp_m3_probe_main.c + xrdp_m3_netdev.c (2-file ko); p188 ELF embeds stripped ko.
#
# New p188 env vars:
#   GO_AFTER_LPORT=1 : do NOT write the GO file before insmod; write it only after the
#       console shows "RX ready + LPORT bring-up OK" (stage3 complete), so host ARP/ICMP
#       starts after LPORT/tx_reply_ready is ready. Uses p188_arp.ps1 with GoWaitMs.
#       Recommended for reason=17 (unknown_da) auto-reply test (e.g. ARP broadcast ff:ff:...).
#   P2_EXTRA=...     : extra module params appended to P2; default 'max_pkts=0' (disables
#       p165 max_pkts=64 early RXQ3 mask so auto-reply stays observable). Set P2_EXTRA=''
#       to reproduce the exact p179 P2 string.
#   P5_OVERRIDE=...  : retained from p179 (override P5 module params).
#
# Recommended p188 parameter rows (board-b1: edit P5_OVERRIDE / env as needed):
#   [A] baseline regression (default, no DP3b params) -- verify p171/p155/p152 behaviour:
#       P5_OVERRIDE='link_cfg=0 phy_init=0 phy_poll=0'
#   [B] multi static ARL entries + DA hit test (host MAC -> LAN1 vport2, plus a second MAC):
#       P5_OVERRIDE='link_cfg=0 phy_init=0 phy_poll=0 arl_add_extra="20:78:52:c9:7d:3c:0:2:0:0;aa:bb:cc:dd:ee:02:0:2:0:0"'
#       expect "ARL add: tag=static ..." / "tag=static1 ..." / "tag=static2 ..." ext=008002 rd=008002 rd_ok=1
#       and independent line "xrdp_m3: dp3b loaded arl_add_extra=... cnt=2 mcast_fwd=0 arl_del_mac="+
#   [C] multicast/broadcast DA test (auto ff:ff:ff:ff:ff:ff + 01:00:5e:00:00:00 + 33:33:00:00:00:00):
#       P5_OVERRIDE='link_cfg=0 phy_init=0 phy_poll=0 arl_mcast_fwd=1 arl_add_vport=2'
#       expect "ARL add: tag=mcast | mcast2 | mcast3 ... ext=008002 rd=008002 rd_ok=1".
#       ARL is exact-MAC keyed: 01:00:5e:7f:ff:fa does NOT hit the 01:00:5e:00:00:00 prefix entry.
#   [D] explicit multicast CSV entry (01:00:5e:7f:ff:fa exact) + delete a stale entry before add:
#       P5_OVERRIDE='link_cfg=0 phy_init=0 phy_poll=0 arl_add_extra="01:00:5e:7f:ff:fa:0:2:0:0" arl_del_mac="aa:bb:cc:dd:ee:ff"'
#       expect "ARL del: tag=del ... op=remove|absent ..." before adds, then "tag=static1 ...".
#   [E] combined with arl_learn=1: static/extra/mcast learned entries removed on exit; pre-existing
#       table entries are never deleted.
#   [F] reason=17 auto-reply after LPORT ready:
#       GO_AFTER_LPORT=1 P5_OVERRIDE='link_cfg=0 phy_init=0 phy_poll=0 arl_add_mac=20:78:52:c9:7d:3c arl_add_vport=2 arl_learn=1'
#       (or without arl_add_mac to make board MAC also unknown_da); ARP broadcast ff:ff:... after GO
#       should hit reason=17 and trigger tx_auto_reply.
#   NOTE: arl_add_extra format mac[:vid[:vport[:sa[:da]]]];... (1..16 entries, vid 0..4095,
#         vport 0..63, sa/da 0=FWD/1=TRAP/2=DROP; omitted fields fall back to arl_add_vid/vport/
#         sa_action/da_action). Strict parse: any bad field -> load fails with -EINVAL + reason.
#   NOTE: arl_mcast_fwd=1 adds ff:ff:ff:ff:ff:ff, 01:00:5e:00:00:00, 33:33:00:00:00:00 with
#         vid=arl_add_vid, vport=arl_add_vport, sa/da=FWD(0).
#   NOTE: p188 single loaded line may be truncated on serial console; check independent
#         "xrdp_m3: dp3b loaded ..." line for arl_add_extra/cnt/mcast_fwd/arl_del_mac.
import os, time, threading, subprocess, sys, glob, shutil
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
BASE='/home/enthlinn/BGW320/port/owrt-test/logs'
TAG=os.environ.get('TAG','p188')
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
DUMP_DELAY=float(os.environ.get('DUMP_DELAY','15.0'))
DUMP_WAIT=float(os.environ.get('DUMP_WAIT','2.0'))
QUIET=int(os.environ.get('QUIET','1'))
GO_AFTER_LPORT=int(os.environ.get('GO_AFTER_LPORT','0'))
P2_EXTRA=os.environ.get('P2_EXTRA','max_pkts=0')
LOADED_MARKER=os.environ.get('LOADED_MARKER','m3-2026-12-30-p188 loaded')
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
p5=os.environ.get('P5_OVERRIDE','link_cfg=0 phy_init=0 phy_poll=0')
log('P5_OVERRIDE='+p5)
log('P2_EXTRA='+repr(P2_EXTRA)+' GO_AFTER_LPORT='+str(GO_AFTER_LPORT))
log('P188 P2='+p2)
log('P188 params: TX_TEST=8 tx_delay=10000 HOLD_MS=%d ARP=%d/%dms ICMP=%d FEED_ENTRIES=%d HW_DUMP_SYSFS=%s'%(HOLD_MS,ARP_COUNT,ARP_GAP_MS,ICMP_COUNT,FEED_ENTRIES,HW_DUMP_SYSFS))
send_chunk(b'\r'); time.sleep(0.3)
send_chunked('echo P188""RDY\r'); ok,dt=wait_for('P188RDY',8); log('shell ready ok=%s dt=%.1f'%(ok,dt))
if not ok:
    send_chunk(b'\x03'); time.sleep(0.3); send_chunked('echo P188""RDY2\r'); ok,dt=wait_for('P188RDY2',8); log('shell ready retry ok=%s'%ok)
idx0=len(data())
send_chunked('if ! lsmod | grep -q bcm_lport_phys; then insmod /lib/modules/6.18.69/bcm_lport_phys.ko; fi; echo P188""LPOK\r'); ok,dt=wait_for('P188LPOK',8,idx0); log('lport preload ok=%s dt=%.1f'%(ok,dt))
send_chunked('echo Y > /sys/module/printk/parameters/ignore_loglevel; echo 7 4 1 7 > /proc/sys/kernel/printk; echo P188""LOGOK\r'); ok,dt=wait_for('P188LOGOK',6); log('loglevel Y/7 ok=%s'%ok)
send_chunked('dmesg -c > /dev/null; echo P188""DMCLR\r'); ok,dt=wait_for('P188DMCLR',6); log('dmesg clear ok=%s'%ok)
shutil.copyfile(PS1_SRC,'/mnt/c/temp/m7-arp/p188_arp.ps1')
GO_WAIT_MS=(STAGE3_TIMEOUT+10)*1000 if GO_AFTER_LPORT else 15000
cf=open(CAP_LOG,'wb')
ps=['/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe','-NoProfile','-ExecutionPolicy','Bypass','-File',PS1_WIN,'-CompId','0','-ArpCount',str(ARP_COUNT),'-BurstMs',str(ARP_GAP_MS),'-IcmpCount',str(ICMP_COUNT),'-HoldMs',str(HOLD_MS),'-GoWaitMs',str(GO_WAIT_MS),'-V6Mcast','0','-Tag',TAG+'cap','-ReadyFile',RDY_WIN,'-GoFile',GO_WIN]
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
        send_chunked(' '*80+'echo P188""QCHK$(cat /sys/module/printk/parameters/ignore_loglevel)_$(cat /proc/sys/kernel/printk)\r'); time.sleep(0.75)
        s=data()[idx_q:]
        if b'P188QCHK' in s and b'N_1 4 1 7' in s:
            quiet_ok=True; log('quiet confirmed attempt=%d'%(attempt+1)); break
        send_chunk(b'\x03'); time.sleep(0.3)
    if not quiet_ok: log('quiet NOT confirmed')
idx_dc=len(data()); send_chunked('dmesg -c > /tmp/'+TAG+'_predump.raw; echo P188""DCCLR\r'); ok,dt=wait_for('P188DCCLR',8,idx_dc); log('pre-dump dmesg cleared ok=%s'%ok)
# p139_dump
idx_hw=len(data())
send_chunked('echo 1 > /sys/module/xrdp_m3_probe/parameters/'+HW_DUMP_SYSFS+'; echo P188""HWDONE=$?\r')
ok,dt=wait_for('P188HWDONE=',15,idx_hw); log('HW dump sysfs=%s trigger ok=%s dt=%.2f'%(HW_DUMP_SYSFS,ok,dt))
time.sleep(DUMP_WAIT)
# early trace dump
idx_tr=len(data())
send_chunked('echo 1 > /sys/module/xrdp_m3_probe/parameters/rnr_trace_early_dump; echo P188""TRRC=$?\r')
ok,dt=wait_for('P188TRRC=',20,idx_tr); log('early trace dump trigger ok=%s dt=%.2f'%(ok,dt))
okd,dt2=wait_for('earlytrace dump done',8,idx_tr); log('earlytrace dump done seen=%s dt=%.2f'%(okd,dt2))
time.sleep(2.0)
# save dmesg
idx_dm=len(data())
send_chunked('dmesg -c > /tmp/'+TAG+'_dmesg.txt; echo P188""DMSAVED $(wc -c < /tmp/'+TAG+'_dmesg.txt)\r')
ok,dt=wait_for('P188DMSAVED',10,idx_dm); log('dmesg saved ok=%s dt=%.2f'%(ok,dt))
idx_cat=len(data())
send_chunked('echo P188""DM_BEGIN; cat /tmp/'+TAG+'_dmesg.txt; echo P188""DM_END\r')
t0=time.time()
while time.time()-t0<60:
    time.sleep(0.2)
    if b'P188DM_END' in data()[idx_cat:]: break
dm=slice_between(data()[idx_cat:], b'P188DM_BEGIN', b'P188DM_END')
if dm: open(DMESG_LOG,'wb').write(dm); log('dmesg dump bytes=%d saved=%s'%(len(dm),DMESG_LOG))
else: log('WARN dmesg dump slice empty')
# final state
idx_fs=len(data())
send_chunked('echo P188""FS_BEGIN; echo RC=$(cat /tmp/'+TAG+'_rc 2>/dev/null); cat /proc/interrupts | grep -E "xrdp|36:|39:|40:|52:|53:|54:"; cat /proc/uptime; echo P188""FS_END\r')
t0=time.time()
while time.time()-t0<8:
    time.sleep(0.15)
    if b'P188FS_END' in data()[idx_fs:]: break
fs=slice_between(data()[idx_fs:], b'P188FS_BEGIN', b'P188FS_END')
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
for key in (b'stage3 complete',b'RX#',b'earlytrace',b'P188',b'P139',b'tx_test',b'bbh_tx',b'COPYSTATE',b'LPORT bring-up done',b'dp3b loaded',b'ARL add:',b'ARL del:'):
    n=allb.count(key)
    if n: kok.append(key.decode(errors='replace')+'='+str(n))
log('console key counts: '+', '.join(kok))
log('saved console bytes='+str(len(allb)))
log('DONE')
