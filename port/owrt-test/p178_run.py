#!/usr/bin/env python3
# p178: p171 ELF baseline regression runner (derived from p171_run.py; P1..P5 identical to p155).
# Original: PH3 per-lport TX (tx_port=1|2|3) + ND1 Stage B thin netdev (m3lanN, default OFF).
# Derived from p155_run.py. Default P1..P5 are IDENTICAL to p155/p152 (baseline regression);
# all PH3/ND1 module params are additive and default OFF.
# Source: xrdp_m3_probe_main.c + xrdp_m3_netdev.c (2-file ko); p178 ELF embeds stripped ko.
#
# Recommended p178 parameter rows (board-b1: edit the P5 line as needed):
#   [A] baseline regression (default, no PH3/ND1 params) -- verify p155/p152 behaviour intact:
#       P5='link_cfg=0 phy_init=0 phy_poll=0'
#   [B] PH3 Stage A per-lport TX (netdev off): tx_setup builds per-lport state for the
#       single tx_port (default 1); test LAN2/LAN3 with tx_port=2 or tx_port=3:
#       P2='... tx_port=2 tx_test=8 ...' (LAN2=port2/vport3, LAN3=port3/vport4)
#       P5='link_cfg=1 phy_init=1 phy_poll=1 phy_wait_ms=30000'
#       expect "tx: port=2 ready=1 flow[...]" and "lport: portN link_cfg rc=..."; DIAG
#       phy_scan guard prints only when lport_ports=0. Multi-port TX setup all at once
#       is exercised in [C]/[D] via netdev_mode=1 + nd_lport_mask.
#   [C] ND1 Stage B LAN1 netdev (kthread + netif_rx default, rx_mode=0):
#       P2='... tx_port=1 tx_test=0 tx_auto_reply=0 ...' (netdev_mode forces them off anyway)
#       P5='link_cfg=1 phy_init=1 phy_poll=1 phy_wait_ms=30000 netdev_mode=1 nd_lport_mask=0xe rx_mode=0'
#       expect "netdev: ready ... ports=1 rx_mode=kthread-netif_rx(0)", "m3lan1 registered ... carrier=off",
#       "netdev: carrier port=1 up=1 dev=m3lan1" when PHY watcher sees Link Up, "ip link set m3lan1 up"
#       then TX via start_xmit -> xrdp_m3_tx_frame_port, RX xrdp_m3_netdev_rx_one -> netif_rx.
#   [D] ND1 Stage B LAN1 NAPI mode (rx_mode=1; hard IRQ + shared NAPI):
#       P5='link_cfg=1 phy_init=1 phy_poll=1 phy_wait_ms=30000 netdev_mode=1 nd_lport_mask=0xe rx_mode=1 napi_budget=64'
#       expect "request IRQ(...)" non-threaded, netdev ready rx_mode=napi(1), NAPI drains rx0/3/4.
#   [E] MAC override / multi-port netdev:
#       P5='... netdev_mode=1 nd_lport_mask=0x6 rx_mode=0 nd_mac=aa:bb:cc:dd:ee:01'
#       (nd_mac applies to lport1 m3lan1; nd_name default m3lan -> m3lan1/m3lan2)
#   NOTE: netdev_mode=1 requires stage=3, lport_ports!=0, and nd_lport_mask bits in lport_ports;
#         it forcibly sets tx_auto_reply=0/tx_test=0 so the legacy test loop does not interact.
#   NOTE: with netdev_mode=1 and rx_mode=0, the kernel kthread drains rings and feeds netif_rx; do NOT
#         expect the legacy tx_auto_reply ARP/ICMP replies (test auto-reply is disabled).
import os, time, threading, subprocess, sys, glob, shutil
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
BASE='/home/enthlinn/BGW320/port/owrt-test/logs'
TAG=os.environ.get('TAG','p178')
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
p1='stage=3 enable_writes=1 lport_ports=0xe rx_budget=16 dump_limit=32 max_pkts=0 diag=1 recycle_rings=1'
p2='feed_entries='+str(FEED_ENTRIES)+' ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 diag_ms='+str(DIAG_MS)+' tx_port=1 tx_test=8 tx_delay_ms=10000 tx_auto_reply=1'
p3='src_mac=20:78:52:c9:7d:3c board_ip=192.168.1.77 host_ip=192.168.1.100 early_trace=1 early_trace_mode=1 early_trace_task=13 early_trace_wakeup_log=1 early_trace_wrap=1'
p4='tcam_trap=2 tcam_post_lport=1 context_cfg=1 def_flow=1 def_flow_action=2'
p5='link_cfg=1 phy_init=1 phy_poll=30 phy_wait_ms=45000 phy_poll_interval_ms=100 netdev_mode=1 nd_lport_mask=0xe rx_mode=0 napi_budget=64'
log('P178 params: TX_TEST=8 tx_delay=10000 HOLD_MS=%d ARP=%d/%dms ICMP=%d FEED_ENTRIES=%d HW_DUMP_SYSFS=%s'%(HOLD_MS,ARP_COUNT,ARP_GAP_MS,ICMP_COUNT,FEED_ENTRIES,HW_DUMP_SYSFS))
send_chunk(b'\r'); time.sleep(0.3)
send_chunked('echo P178""RDY\r'); ok,dt=wait_for('P178RDY',8); log('shell ready ok=%s dt=%.1f'%(ok,dt))
if not ok:
    send_chunk(b'\x03'); time.sleep(0.3); send_chunked('echo P178""RDY2\r'); ok,dt=wait_for('P178RDY2',8); log('shell ready retry ok=%s'%ok)
idx0=len(data())
send_chunked('if ! lsmod | grep -q bcm_lport_phys; then insmod /lib/modules/6.18.69/bcm_lport_phys.ko; fi; echo P178""LPOK\r'); ok,dt=wait_for('P178LPOK',8,idx0); log('lport preload ok=%s dt=%.1f'%(ok,dt))
send_chunked('echo Y > /sys/module/printk/parameters/ignore_loglevel; echo 7 4 1 7 > /proc/sys/kernel/printk; echo P178""LOGOK\r'); ok,dt=wait_for('P178LOGOK',6); log('loglevel Y/7 ok=%s'%ok)
send_chunked('dmesg -c > /dev/null; echo P178""DMCLR\r'); ok,dt=wait_for('P178DMCLR',6); log('dmesg clear ok=%s'%ok)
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
    if not loaded and b'm3-2026-12-26-p171 loaded' in s:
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
        send_chunked(' '*80+'echo P178""QCHK$(cat /sys/module/printk/parameters/ignore_loglevel)_$(cat /proc/sys/kernel/printk)\r'); time.sleep(0.75)
        s=data()[idx_q:]
        if b'P178QCHK' in s and b'N_1 4 1 7' in s:
            quiet_ok=True; log('quiet confirmed attempt=%d'%(attempt+1)); break
        send_chunk(b'\x03'); time.sleep(0.3)
    if not quiet_ok: log('quiet NOT confirmed')
idx_dc=len(data()); send_chunked('dmesg -c > /tmp/'+TAG+'_predump.raw; echo P178""DCCLR\r'); ok,dt=wait_for('P178DCCLR',8,idx_dc); log('pre-dump dmesg cleared ok=%s'%ok)
# p139_dump
idx_hw=len(data())
send_chunked('echo 1 > /sys/module/xrdp_m3_probe/parameters/'+HW_DUMP_SYSFS+'; echo P178""HWDONE=$?\r')
ok,dt=wait_for('P178HWDONE=',15,idx_hw); log('HW dump sysfs=%s trigger ok=%s dt=%.2f'%(HW_DUMP_SYSFS,ok,dt))
time.sleep(DUMP_WAIT)
# early trace dump
idx_tr=len(data())
send_chunked('echo 1 > /sys/module/xrdp_m3_probe/parameters/rnr_trace_early_dump; echo P178""TRRC=$?\r')
ok,dt=wait_for('P178TRRC=',20,idx_tr); log('early trace dump trigger ok=%s dt=%.2f'%(ok,dt))
okd,dt2=wait_for('earlytrace dump done',8,idx_tr); log('earlytrace dump done seen=%s dt=%.2f'%(okd,dt2))
time.sleep(2.0)
# save dmesg
idx_dm=len(data())
send_chunked('dmesg -c > /tmp/'+TAG+'_dmesg.txt; echo P178""DMSAVED $(wc -c < /tmp/'+TAG+'_dmesg.txt)\r')
ok,dt=wait_for('P178DMSAVED',10,idx_dm); log('dmesg saved ok=%s dt=%.2f'%(ok,dt))
idx_cat=len(data())
send_chunked('echo P178""DM_BEGIN; cat /tmp/'+TAG+'_dmesg.txt; echo P178""DM_END\r')
t0=time.time()
while time.time()-t0<60:
    time.sleep(0.2)
    if b'P178DM_END' in data()[idx_cat:]: break
dm=slice_between(data()[idx_cat:], b'P178DM_BEGIN', b'P178DM_END')
if dm: open(DMESG_LOG,'wb').write(dm); log('dmesg dump bytes=%d saved=%s'%(len(dm),DMESG_LOG))
else: log('WARN dmesg dump slice empty')
# final state
idx_fs=len(data())
send_chunked('echo P178""FS_BEGIN; echo RC=$(cat /tmp/'+TAG+'_rc 2>/dev/null); cat /proc/interrupts | grep -E "xrdp|36:|39:|40:|52:|53:|54:"; cat /proc/uptime; echo P178""FS_END\r')
t0=time.time()
while time.time()-t0<8:
    time.sleep(0.15)
    if b'P178FS_END' in data()[idx_fs:]: break
fs=slice_between(data()[idx_fs:], b'P178FS_BEGIN', b'P178FS_END')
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
for key in (b'stage3 complete',b'RX#',b'earlytrace',b'P178',b'P139',b'tx_test',b'bbh_tx',b'COPYSTATE',b'LPORT bring-up done'):
    n=allb.count(key)
    if n: kok.append(key.decode(errors='replace')+'='+str(n))
log('console key counts: '+', '.join(kok))
log('saved console bytes='+str(len(allb)))
log('DONE')
