#!/usr/bin/env python3
import os,time,sys
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'
OUT=sys.argv[1] if len(sys.argv)>1 else 'port/owrt-test/logs/p137stock-dma-probe.txt'
CMDS=[
 '/driver/rnr_regs get cfg_psram_cfg RNR_1',
 '/driver/rnr_regs get cfg_ddr_cfg RNR_1',
 '/driver/rnr_regs get cfg_stall_cnt1 RNR_1',
 '/driver/rnr_regs get cfg_stall_cnt2 RNR_1',
 '/driver/rnr_regs get cfg_int_ctrl RNR_1',
 '/driver/rnr_regs get cfg_int_mask RNR_1',
 '/driver/rnr_regs get cfg_gen_cfg RNR_1',
 '/driver/rnr_regs get cfg_pc_sts RNR_1',
 '/driver/qm get rnr_group_cfg 8',
 '/driver/qm get pdfifo_ptr 267',
 '/driver/qm get pdfifo_ptr 268',
 '/driver/qm get update_fifo_ptr 8',
 '/driver/qm get total_valid_cnt 267',
 '/driver/qm get total_valid_cnt 268',
 '/driver/qm get dqm_valid_cnt 267',
 '/driver/qm get dqm_valid_cnt 268',
 '/driver/qm get q_context 267',
 '/driver/qm get q_context 268',
]
def read_all():
    with open(LOG,'rb') as f: return f.read()
def send(b):
    with open(IN+'.tmp','wb') as f: f.write(b)
    os.replace(IN+'.tmp',IN)
    for _ in range(200):
        if not os.path.exists(IN): return
        time.sleep(0.02)
out=open(OUT,'w')
for i,cmd in enumerate(CMDS):
    end_mark='MARK_%02d_END'%i
    sh=("echo M\"%s\"; dmesg -c >/dev/null; /tmp/bdmfcli '%s' >/dev/null 2>&1; sleep 1; "
        "dmesg -c > /tmp/dm_%02d.raw; echo SIZE$(wc -c < /tmp/dm_%02d.raw); head -n 80 /tmp/dm_%02d.raw; "
        "echo M\"%s\"\r") % (end_mark,cmd,i,i,i,end_mark)
    pos=len(read_all())
    send(sh.encode())
    dl=time.time()+12; data=b''
    while time.time()<dl:
        time.sleep(0.15); data=read_all()[pos:]
        if end_mark.encode() in data:
            time.sleep(0.25); data=read_all()[pos:]; break
    txt=data.decode('utf-8','replace').replace('\r','')
    out.write('### CMD %d: %s\n'%(i,cmd)); out.write(txt+'\n'); out.flush()
    print('CMD %d done len %d'%(i,len(txt)), flush=True)
out.close()