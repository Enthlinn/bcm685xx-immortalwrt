#!/usr/bin/env python3
import os, time, threading, subprocess, sys, glob, shutil, re
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
BASE='/home/enthlinn/BGW320/port/owrt-test/logs'
TAG=os.environ.get('TAG','p133')
ITERS=os.environ.get('CAP_ITERS','110')
CAP_WAIT=int(os.environ.get('CAP_WAIT','220'))
INSMOD_LOG=f'{BASE}/{TAG}-insmod-console.txt'
RUN_LOG=f'{BASE}/{TAG}-run-console.txt'
CAP_LOG=f'{BASE}/{TAG}-capture-console.txt'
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
    with open(RUN_LOG,'a') as f: f.write(msg+'\n')
    print(msg,flush=True)
os.makedirs(BASE, exist_ok=True)
open(INSMOD_LOG,'wb').close(); open(RUN_LOG,'w').close()
th=threading.Thread(target=collector,daemon=True); th.start()
p1='stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 dump_limit=16 max_pkts=64 diag=1 recycle_rings=1'
p2='feed_entries=16384 ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 diag_ms=2000 tx_port=1 tx_test=8 tx_gap_ms=500'
p3='tx_auto_reply=1 board_ip=192.168.1.77 host_ip=192.168.1.100 src_mac=20:78:52:c9:7d:3c def_flow=1 def_flow_action=2 link_cfg=0'
p4='tcam_trap=0 phy_init=0 phy_poll=0 sample_dur_ms=30000 sample_interval_ms=1 sample_max_lines=500'
p5='rnr_trace_auto=1 rnr_trace_ms=1000 rnr_trace_task=13 rnr_trace_mode=1 rnr_trace_wakeup_log=1 rnr_trace_auto_delay_ms=3000'
params=' '.join([p1,p2,p3,p4,p5])
log('P133 params='+params)
ps=['/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe','-NoProfile','-ExecutionPolicy','Bypass','-File','C:\\temp\\m7-arp\\p130_capture.ps1','-CompId','0','-Iterations',ITERS,'-SleepMs','500','-IcmpEvery','0','-Tag',TAG+'cap']
cf=open(CAP_LOG,'wb')
cap=subprocess.Popen(ps,stdout=cf,stderr=subprocess.STDOUT)
log('capture started pid='+str(cap.pid))
time.sleep(7.5)
log('sending insmod at '+time.strftime('%H:%M:%S'))
send_chunked("P1='"+p1+"'\r"); time.sleep(0.25)
send_chunked("P2='"+p2+"'\r"); time.sleep(0.25)
send_chunked("P3='"+p3+"'\r"); time.sleep(0.25)
send_chunked("P4='"+p4+"'\r"); time.sleep(0.25)
send_chunked("P5='"+p5+"'\r"); time.sleep(0.35)
cmd='(insmod /lib/modules/6.18.69/xrdp_m3_probe.ko $P1 $P2 $P3 $P4 $P5; echo $? > /tmp/'+TAG+'_rc) > /tmp/'+TAG+'_insmod.log 2>&1 &\r'
send_chunked(cmd)
t_start=time.time(); stage3=None; txdone=None; lport=None; armed=None; trun=None; tdone=None; sdone=None; sstart=None
dl=time.time()+110
while time.time()<dl:
    time.sleep(0.4)
    s=data(); el=time.time()-t_start
    if lport is None and b'LPORT bring-up done' in s:
        lport=el; log('LPORT done seen at +%.1fs'%lport)
    if stage3 is None and b'stage3 complete' in s:
        stage3=el; log('stage3 complete seen at +%.1fs'%stage3)
        dl=min(dl, time.time()+80)
    if txdone is None and b'tx_test: done' in s:
        txdone=el; log('tx_test done seen at +%.1fs'%txdone)
    if 0:
        pass
    if sstart is None and b'sampler start' in s:
        sstart=el; log('sampler start seen at +%.1fs'%sstart)
    if armed is None and b'rnr_trace_auto armed' in s:
        armed=el; log('rnr_trace_auto armed seen at +%.1fs'%armed)
    if trun is None and b'rnr_trace_auto run task13' in s:
        trun=el; log('rnr_trace_auto run task13 seen at +%.1fs'%trun)
    if tdone is None and b'rnr_trace_auto done' in s:
        tdone=el; log('rnr_trace_auto done seen at +%.1fs'%tdone)
    if sdone is None and b'sampler done' in s:
        sdone=el; log('sampler done seen at +%.1fs'%sdone)
    if stage3 is not None:
        # finish once both sample/trace done and host traffic window >=40s after stage3
        if sdone is not None and tdone is not None and el>=stage3+40:
            break
        if el>=stage3+70:
            log('timeout waiting sample/trace markers at +%.1fs'%el); break
log('stage3=%s lport=%s txdone=%s sstart=%s armed=%s trun=%s tdone=%s sdone=%s elapsed=%.1f'%(
    stage3,lport,txdone,sstart,armed,trun,tdone,sdone,time.time()-t_start))
# ensure host traffic window >= stage3+40
if stage3 is not None:
    while time.time()-t_start < stage3+40.5: time.sleep(0.5)
# quiet console
send_chunk(b'\x03'); time.sleep(0.4)
quiet_ok=False
for attempt in range(5):
    send_chunked(' '*120+'echo N > /sys/module/printk/parameters/ignore_loglevel\r'); time.sleep(0.5)
    send_chunked(' '*120+"echo 1 4 1 7 > /proc/sys/kernel/printk\r"); time.sleep(0.7)
    send_chunked(' '*80+'echo QUIETCHK$(cat /sys/module/printk/parameters/ignore_loglevel)_$(cat /proc/sys/kernel/printk)\r'); time.sleep(0.7)
    s=data()
    if b'QUIETCHK' in s and b'N_1 4 1 7' in s[-30000:]:
        log('quiet confirmed attempt='+str(attempt+1)); quiet_ok=True; break
    send_chunk(b'\x03'); time.sleep(0.3)
if not quiet_ok:
    log('quiet NOT confirmed; continuing')
# save pre-exp dmesg to board /tmp (clears dmesg ring)
send_chunked('dmesg -c > /tmp/'+TAG+'_pre_exp.raw\r'); time.sleep(0.6)
log('saved pre-exp dmesg to /tmp/'+TAG+'_pre_exp.raw')
def send_cmd(cmd, gap=0.15):
    send_chunked(cmd+'\r'); time.sleep(gap)
def wait_seen(needle, timeout, count=1, start=0):
    t=time.time()
    while time.time()-t<timeout:
        s=data()
        if s.count(needle, start)>=count: return True
        time.sleep(0.15)
    return False
exp_marks={}
for mode,n in ((1,1),(2,2),(3,3)):
    mb=f'EXP{n}_BEGIN'; md=f'EXP{n}_DUMP_BEGIN'; me=f'EXP{n}_DUMP_END'
    log('exp %d mode %d BEGIN at %.1f'%(n,mode,time.time()-t_start))
    send_cmd(f'echo {mb}'); time.sleep(0.3)
    send_cmd('dmesg -c > /dev/null'); time.sleep(0.3)
    send_cmd(f'echo {mode} > /sys/module/xrdp_m3_probe/parameters/exp_run', gap=0.3)
    time.sleep(3.0)
    send_cmd('echo 1 > /sys/module/xrdp_m3_probe/parameters/diag_dump', gap=0.3)
    time.sleep(1.3)
    send_cmd(f'dmesg -c > /tmp/{TAG}_exp{n}.raw', gap=0.5)
    send_cmd(f'echo {md}'); time.sleep(0.3)
    send_cmd(f'cat /tmp/{TAG}_exp{n}.raw', gap=0.2)
    time.sleep(4.0)
    send_cmd(f'echo {me}', gap=0.3)
    ok=wait_seen(me, 8.0, count=2)
    log('exp %d mode %d END seen=%s at %.1f'%(n,mode,ok,time.time()-t_start))
    time.sleep(2.0)
log('experiments done; waiting capture to finish')
try:
    rc=cap.wait(timeout=CAP_WAIT); log('capture done rc='+str(rc))
except Exception as e:
    log('capture wait err='+str(e)); cap.kill()
cf.close()
time.sleep(0.8); stop=True; th.join(timeout=2)
raw=bytes(buf)
open(INSMOD_LOG,'wb').write(raw)
log('saved insmod console bytes='+str(len(raw)))
# split sample/trace section and exp sections
key_re=re.compile(br'xrdp[-_]m3: (?:sampler|sample\[|rnr_trace|stage3 RNR trace|stage3 complete|LPORT bring-up|tcam_trap|RX#|tx: auto-reply|tx_test: done)')
lines=[]
for ln in raw.replace(b'\r',b'\n').split(b'\n'):
    if key_re.search(ln):
        lines.append(ln.decode('utf-8','replace'))
open(f'{BASE}/{TAG}-sample-trace-lines.txt','w').write('\n'.join(lines)+'\n')
log('saved sample/trace lines='+str(len(lines)))
for n in (1,2,3):
    sb=raw.find(f'EXP{n}_BEGIN'.encode())
    se=raw.rfind(f'EXP{n}_DUMP_END'.encode())
    if sb>=0 and se>sb:
        open(f'{BASE}/{TAG}-exp{n}.txt','wb').write(raw[sb:se+len(f'EXP{n}_DUMP_END')+1])
        log('saved exp%d bytes=%d'%(n,se+len(f'EXP{n}_DUMP_END')+1-sb))
    else:
        log('exp%d slice not found sb=%d se=%d'%(n,sb,se))
# pre-exp filtered slice (from console quiet marker area as fallback)
cands=sorted(glob.glob('/mnt/c/temp/m7-arp/'+TAG+'cap-*-report.txt'), key=os.path.getmtime)
if cands:
    rep=cands[-1]
    shutil.copyfile(rep, f'{BASE}/{TAG}-cap-report.txt')
    utf=rep[:-len('-report.txt')]+'.utf8.txt'
    if os.path.exists(utf):
        shutil.copyfile(utf, f'{BASE}/{TAG}-cap-pktmon-utf8.txt')
    log('copied report='+rep)
else:
    log('no capture report found')
log('DONE')
