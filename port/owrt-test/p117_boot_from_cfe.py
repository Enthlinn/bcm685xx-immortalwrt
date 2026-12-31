import os,time
LOG='/mnt/c/temp/serial.log'; IN='/mnt/c/temp/serial.in'; OUT='/home/enthlinn/BGW320/port/owrt-test/logs/board-p117.log'
def read_new(pos):
    with open(LOG,'rb') as f:
        f.seek(pos); return f.read()
def send(b):
    with open(IN,'wb') as f: f.write(b)
pos=os.path.getsize(LOG)
time.sleep(0.3)
d=read_new(pos)
print('tail_before:', d[-200:].decode('utf-8','replace').replace('\r',''))
send(b'\r'); time.sleep(0.5)
pos=os.path.getsize(LOG)-200 if os.path.getsize(LOG)>200 else 0
send(b'set_port 1\r'); time.sleep(1.5)
send(b'ldt 192.168.1.100:k618p116.dtb\r'); time.sleep(2.0)
send(b'r 192.168.1.100:k618p116.elf\r'); time.sleep(1.5)
deadline=time.time()+95; booted=False; panic=False
while time.time()<deadline:
    time.sleep(2); d=read_new(pos)
    if b'Kernel panic' in d: panic=True; break
    if b'root@ImmortalWrt' in d: booted=True; break
print('booted',booted,'panic',panic,flush=True)
d=read_new(pos)
open(OUT,'wb').write(d)
print('saved',len(d))
print(d[-1800:].decode('utf-8','replace').replace('\r',''))