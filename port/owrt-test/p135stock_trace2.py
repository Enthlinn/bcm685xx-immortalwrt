import os,time,subprocess,shutil,re,sys
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
PS='/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe'
logs='port/owrt-test/logs'
tag='p135t13long2'
wdir='/mnt/c/temp/m7-arp'
ready_w=wdir+'/'+tag+'ready.txt'; go_w=wdir+'/'+tag+'go.txt'
ready_win='C:\\temp\\m7-arp\\'+tag+'ready.txt'; go_win='C:\\temp\\m7-arp\\'+tag+'go.txt'
for f in (ready_w,go_w):
    try: os.remove(f)
    except FileNotFoundError: pass
def read_all():
    with open(LOG,'rb') as f: return f.read()
def send_raw(b):
    p=IN+'.tmp'
    with open(p,'wb') as f: f.write(b)
    os.replace(p,IN)
    for _ in range(80):
        if not os.path.exists(IN): return
        time.sleep(0.05)
def send_wait(cmd, marker, timeout=10):
    pos=len(read_all())
    send_raw(cmd)
    dl=time.time()+timeout; data=b''
    while time.time()<dl:
        time.sleep(0.2); data=read_all()[pos:]
        if marker in data:
            time.sleep(0.35); data=read_all()[pos:]; break
    return data
cap_cmd=[PS,'-NoProfile','-ExecutionPolicy','Bypass','-File','C:\\temp\\m7-arp\\p134_arp.ps1',
 '-Tag',tag,'-ArpCount','30','-BurstMs','80','-IcmpCount','3','-HoldMs','12000',
 '-ReadyFile',ready_win,'-GoFile',go_win]
cap_out=open(os.path.join(logs,'p135stock-trace2-capture-console.txt'),'wb')
cap=subprocess.Popen(cap_cmd, stdout=cap_out, stderr=subprocess.STDOUT)
dl=time.time()+20
while time.time()<dl and not os.path.exists(ready_w): time.sleep(0.2)
print('ready', os.path.exists(ready_w), flush=True)
if not os.path.exists(ready_w):
    cap.kill(); sys.exit('no ready')
for val in ('1','0'):
    send_wait(b"/tmp/bdmfcli 'driver rnr_regs set reset_trace_fifo RNR_1 "+val.encode()+b"'\r", b'CLOSE', 5); time.sleep(0.25)
for val in ('1','0'):
    send_wait(b"/tmp/bdmfcli 'driver rnr_regs set clear_trace_fifo_overrun RNR_1 "+val.encode()+b"'\r", b'CLOSE', 5); time.sleep(0.25)
start_pos=len(read_all())
send_raw(b"echo T2START; /tmp/bdmfcli '/misc mw 0xffff800084d2a100 w 0x7'; /tmp/bdmfcli '/misc mr 0xffff800084d2a100 w 3'; echo T2ST\'\'ARTDONE\r")
dl=time.time()+8; d=b''
while time.time()<dl:
    time.sleep(0.2); d=read_all()[start_pos:]
    if b'T2STARTDONE' in d: time.sleep(0.3); d=read_all()[start_pos:]; break
open(os.path.join(logs,'p135stock-trace2-start.txt'),'wb').write(d)
print('start slice', len(d), b'T2STARTDONE' in d, flush=True)
open(go_w,'w').write('go')
t_go=time.time()
time.sleep(12.0)
stop_pos=len(read_all())
send_raw(b"echo T2STOP; /tmp/bdmfcli '/misc mw 0xffff800084d2a100 w 0xf'; /tmp/bdmfcli '/misc mr 0xffff800084d2a100 w 3'; echo T2ST\'\'OPDONE\r")
dl=time.time()+8; d2=b''
while time.time()<dl:
    time.sleep(0.2); d2=read_all()[stop_pos:]
    if b'T2STOPDONE' in d2: time.sleep(0.3); d2=read_all()[stop_pos:]; break
open(os.path.join(logs,'p135stock-trace2-stop.txt'),'wb').write(d2)
print('stop slice', len(d2), b'T2STOPDONE' in d2, 'go_to_stop', round(time.time()-t_go,2), flush=True)
csv_pos=len(read_all())
send_raw(b"rm -f /var/log/trace_log.csv; /tmp/bdmfcli 'driver drv_shell dt RNR_1 1'; wc -l /var/log/trace_log.csv; cat /var/log/trace_log.csv; echo T2\'\'CSVDONE\r")
dl=time.time()+20; d3=b''
while time.time()<dl:
    time.sleep(0.3); d3=read_all()[csv_pos:]
    if b'T2CSVDONE' in d3: time.sleep(0.4); d3=read_all()[csv_pos:]; break
open(os.path.join(logs,'p135stock-trace2-csv-console.txt'),'wb').write(d3)
text=d3.decode('utf-8','replace').replace('\r','')
rows=[l.strip() for l in text.splitlines() if re.match(r'^1,\d+,', l.strip())]
print('csv rows', len(rows), 'done', b'T2CSVDONE' in d3, flush=True)
open(os.path.join(logs,'p135stock-trace2_log.csv'),'w').write('\n'.join(rows)+'\n')
try: cap.wait(timeout=45)
except subprocess.TimeoutExpired:
    print('capture still running', flush=True); cap.wait(timeout=30)
cap_out.close()
reps=sorted([f for f in os.listdir(wdir) if f.startswith(tag+'-') and f.endswith('-report.txt')], key=lambda f: os.path.getmtime(wdir+'/'+f))
if reps:
    rep=reps[-1]; base=wdir+'/'+rep
    shutil.copy(base, os.path.join(logs,'p135stock-trace2-cap-report.txt'))
    stem=base[:-len('-report.txt')]
    for suf,dst in (('.utf8.txt','p135stock-trace2-cap-pktmon-utf8.txt'),('.etl','p135stock-trace2-cap.etl'),('.txt','p135stock-trace2-cap-pktmon.txt')):
        if os.path.exists(stem+suf): shutil.copy(stem+suf, os.path.join(logs,dst))
    print('report', rep)
    print('\n'.join(open(os.path.join(logs,'p135stock-trace2-cap-report.txt')).read().splitlines()[:18]))
else:
    print('no report')