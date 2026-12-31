#!/usr/bin/env python3
# p141: A/B skip_ubus_reconfig=1 -> expect stock_match=0 and old hang
import os,time,threading,subprocess,glob,shutil,sys
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
BASE='/home/enthlinn/BGW320/port/owrt-test/logs'
TAG=os.environ.get('TAG','p141')
KO=os.environ.get('KO','/lib/modules/6.18.69/xrdp_m3_probe.ko')
INSMOD_LOG=f'{BASE}/{TAG}-insmod-console.txt'; RUN_LOG=f'{BASE}/{TAG}-run-console.txt'
CAP_LOG=f'{BASE}/{TAG}-capture-console.txt'; DMESG_LOG=f'{BASE}/{TAG}-dmesg.txt'
PS1_SRC='/home/enthlinn/BGW320/port/owrt-test/p134_arp.ps1'; PS1_WIN='C:\\temp\\m7-arp\\p134_arp.ps1'
RDY_WIN=f'C:\\temp\\m7-arp\\{TAG}cap.ready'; RDY_UNIX=f'/mnt/c/temp/m7-arp/{TAG}cap.ready'
GO_WIN=f'C:\\temp\\m7-arp\\{TAG}cap.go'; GO_UNIX=f'/mnt/c/temp/m7-arp/{TAG}cap.go'
ARP=int(os.environ.get('ARP','12')); GAP=int(os.environ.get('GAP','500')); ICMP=int(os.environ.get('ICMP','2')); HOLD=int(os.environ.get('HOLD','18000'))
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
p1='stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 dump_limit=16 max_pkts=32 diag=1 recycle_rings=1'
p2='feed_entries=16384 ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 diag_ms=2000 tx_port=1 tx_test=0 tx_auto_reply=0'
p3='src_mac=20:78:52:c9:7d:3c board_ip=192.168.1.77 host_ip=192.168.1.100 tcam_trap=0 def_flow=1 def_flow_action=2'
p4='link_cfg=0 phy_init=0 phy_poll=0 early_trace=1 early_trace_wrap=1 skip_ubus_reconfig=1'
log('P141 A/B params: skip_ubus_reconfig=1 tx_test=0 tx_auto_reply=0 ARP=%d/%dms ICMP=%d HOLD=%d'%(ARP,GAP,ICMP,HOLD))
send_chunk(b'\r'); time.sleep(0.3)
send_chunked('echo P141""RDY\r'); ok,dt=wait_for('P141RDY',8); log('shell ready ok=%s dt=%.1f'%(ok,dt))
if not ok:
    send_chunk(b'\x03'); time.sleep(0.3); send_chunked('echo P141""RDY2\r'); ok,dt=wait_for('P141RDY2',8); log('shell ready retry ok=%s'%ok)
idx0=len(data())
send_chunked('if ! lsmod | grep -q bcm_lport_phys; then insmod /lib/modules/6.18.69/bcm_lport_phys.ko; fi; echo P141""LPOK\r'); ok,dt=wait_for('P141LPOK',8,idx0); log('lport preload ok=%s dt=%.1f'%(ok,dt))
send_chunked('echo Y > /sys/module/printk/parameters/ignore_loglevel; echo 7 4 1 7 > /proc/sys/kernel/printk; echo P141""LOGOK\r'); ok,dt=wait_for('P141LOGOK',6); log('loglevel Y/7 ok=%s'%ok)
send_chunked('dmesg -c > /dev/null; echo P141""DMCLR\r'); ok,dt=wait_for('P141DMCLR',6); log('dmesg clear ok=%s'%ok)
shutil.copyfile(PS1_SRC,'/mnt/c/temp/m7-arp/p134_arp.ps1')
cf=open(CAP_LOG,'wb')
ps=['/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe','-NoProfile','-ExecutionPolicy','Bypass','-File',PS1_WIN,'-CompId','0','-ArpCount',str(ARP),'-BurstMs',str(GAP),'-IcmpCount',str(ICMP),'-HoldMs',str(HOLD),'-V6Mcast','0','-Tag',TAG+'cap','-ReadyFile',RDY_WIN,'-GoFile',GO_WIN]
cap=subprocess.Popen(ps,stdout=cf,stderr=subprocess.STDOUT); log('capture started pid=%d'%cap.pid)
ready=False; t0=time.time()
while time.time()-t0<15:
    if os.path.exists(RDY_UNIX): ready=True; break
    time.sleep(0.05)
log('pktmon ready=%s wait=%.2fs'%(ready,time.time()-t0))
if not ready: log('ERROR pktmon ready missing'); cap.kill(); stop=True; th.join(timeout=2); sys.exit(2)
send_chunked("P1='"+p1+"'\r"); time.sleep(0.20)
send_chunked("P2='"+p2+"'\r"); time.sleep(0.20)
send_chunked("P3='"+p3+"'\r"); time.sleep(0.20)
send_chunked("P4='"+p4+"'\r"); time.sleep(0.25)
idx_before=len(data()); t_ins=time.time(); log('sending insmod at '+time.strftime('%H:%M:%S'))
send_chunked('(insmod '+KO+' $P1 $P2 $P3 $P4; echo $? > /tmp/'+TAG+'_rc) > /tmp/'+TAG+'_insmod.log 2>&1 &\r')
stage3=False; lp=False; loaded=False; dl=t_ins+150
while time.time()<dl:
    time.sleep(0.12); s=data()[idx_before:]
    if not loaded and b'm3-2026-12-26-p140 loaded' in s: loaded=True; log('module loaded +%.2fs'%(time.time()-t_ins))
    if not lp and b'LPORT bring-up done' in s: lp=True; log('LPORT done +%.2fs'%(time.time()-t_ins))
    if b'RX ready + LPORT bring-up OK' in s: stage3=True; log('stage3 complete RX+LPORT +%.2fs'%(time.time()-t_ins)); break
if not stage3: log('ERROR stage3 timeout'); stop=True; th.join(timeout=2); open(INSMOD_LOG,'wb').write(bytes(buf)); sys.exit(3)
time.sleep(2.0)
open(GO_UNIX,'w').write('go'); log('GO written after LPORT at '+time.strftime('%H:%M:%S'))
burst=False; t0=time.time()
while time.time()-t0<40:
    try:
        c=open(CAP_LOG,'rb').read()
        if b'P134_BURST_DONE' in c: burst=True; break
    except Exception: pass
    time.sleep(0.2)
log('host burst done seen=%s after %.2fs'%(burst,time.time()-t0))
time.sleep(5.0)
# quiet
quiet_ok=False
send_chunk(b'\x03'); time.sleep(0.4)
for attempt in range(8):
    send_chunked(' '*120+'echo N > /sys/module/printk/parameters/ignore_loglevel\r'); time.sleep(0.40)
    send_chunked(' '*120+'echo 1 4 1 7 > /proc/sys/kernel/printk\r'); time.sleep(0.75)
    idx_q=len(data())
    send_chunked(' '*80+'echo P141""QCHK$(cat /sys/module/printk/parameters/ignore_loglevel)_$(cat /proc/sys/kernel/printk)\r'); time.sleep(0.75)
    s=data()[idx_q:]
    if b'P141QCHK' in s and b'N_1 4 1 7' in s: quiet_ok=True; log('quiet confirmed attempt=%d'%(attempt+1)); break
    send_chunk(b'\x03'); time.sleep(0.3)
if not quiet_ok: log('quiet NOT confirmed')
idx_dc=len(data()); send_chunked('dmesg -c > /tmp/'+TAG+'_predump.raw; echo P141""DCCLR\r'); ok,dt=wait_for('P141DCCLR',8,idx_dc); log('pre-dump dmesg cleared ok=%s'%ok)
idx_hw=len(data()); send_chunked('echo 1 > /sys/module/xrdp_m3_probe/parameters/p139_dump; echo P141""HWDONE=$?\r'); ok,dt=wait_for('P141HWDONE=',15,idx_hw); log('p139_dump trigger ok=%s dt=%.2f'%(ok,dt)); time.sleep(2.0)
idx_tr=len(data()); send_chunked('echo 1 > /sys/module/xrdp_m3_probe/parameters/rnr_trace_early_dump; echo P141""TRRC=$?\r'); ok,dt=wait_for('P141TRRC=',20,idx_tr); log('early trace trigger ok=%s dt=%.2f'%(ok,dt)); time.sleep(2.0)
idx_dm=len(data()); send_chunked('dmesg -c > /tmp/'+TAG+'_dmesg.txt; echo P141""DMSAVED $(wc -c < /tmp/'+TAG+'_dmesg.txt)\r'); ok,dt=wait_for('P141DMSAVED',10,idx_dm); log('dmesg saved ok=%s dt=%.2f'%(ok,dt))
idx_cat=len(data()); send_chunked('echo P141""DM_BEGIN; cat /tmp/'+TAG+'_dmesg.txt; echo P141""DM_END\r')
t0=time.time()
while time.time()-t0<60:
    time.sleep(0.2)
    if b'P141DM_END' in data()[idx_cat:]: break
dm=slice_between(data()[idx_cat:], b'P141DM_BEGIN', b'P141DM_END')
if dm: open(DMESG_LOG,'wb').write(dm); log('dmesg dump bytes=%d'%len(dm))
else: log('WARN dmesg dump slice empty')
idx_fs=len(data()); send_chunked('echo P141""FS_BEGIN; echo RC=$(cat /tmp/'+TAG+'_rc 2>/dev/null); cat /proc/interrupts | grep -E "xrdp|36:|39:|40:|52:|53:|54:"; cat /proc/uptime; echo P141""FS_END\r')
t0=time.time()
while time.time()-t0<8:
    time.sleep(0.15)
    if b'P141FS_END' in data()[idx_fs:]: break
fs=slice_between(data()[idx_fs:], b'P141FS_BEGIN', b'P141FS_END')
if fs: open(f'{BASE}/{TAG}-final-state.txt','wb').write(fs); log('final state saved bytes=%d'%len(fs))
log('waiting capture'); 
try: rc=cap.wait(timeout=40); log('capture done rc='+str(rc))
except Exception as e: log('capture wait err='+str(e)); cap.kill()
cf.close(); time.sleep(0.5)
cands=sorted(glob.glob('/mnt/c/temp/m7-arp/'+TAG+'cap-*-report.txt'),key=os.path.getmtime)
if cands:
    rep=cands[-1]; shutil.copyfile(rep,f'{BASE}/{TAG}-cap-report.txt')
    for suf,out in [('.utf8.txt','-cap-pktmon-utf8.txt'),('.etl','-cap.etl')]:
        src=rep[:-len('-report.txt')]+suf
        if os.path.exists(src): shutil.copyfile(src,f'{BASE}/{TAG}{out}')
    log('copied capture report='+rep)
else: log('no capture report found')
stop=True; th.join(timeout=2); allb=bytes(buf); open(INSMOD_LOG,'wb').write(allb)
log('console bytes='+str(len(allb))); log('DONE')
