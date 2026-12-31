#!/usr/bin/env python3
# p214 single-variable matrix variant test (board already booted with TAG=p214<V>)
# Usage: python3 p214_variant.py <A|C|D|F|B|F2>
import os, re, sys, time, subprocess, shutil

v = sys.argv[1]
LOGDIR = '/home/enthlinn/BGW320/port/owrt-test/logs'
SER = '/mnt/c/temp/serial.log'
SIN = '/mnt/c/temp/serial.in'
PS1 = r"C:\temp\m8-e3\p210-maxtest.ps1"
POWERSHELL = '/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe'
CALLNO = 0

def logpath(name):
    n = name
    if n.startswith(v + '-'):
        n = n[len(v)+1:]
    if n.endswith('.txt'):
        n = n[:-4]
    return os.path.join(LOGDIR, f'p214-{v}-{n}.txt')

def send_chunk(b):
    tmp = SIN + '.tmp'
    with open(tmp, 'wb') as f:
        f.write(b)
    os.replace(tmp, SIN)
    t = time.time()
    while os.path.exists(SIN) and time.time() - t < 1.0:
        time.sleep(0.03)
    time.sleep(0.10)

def send_chunked(s):
    b = s.encode()
    for i in range(0, len(b), 48):
        send_chunk(b[i:i+48])

def sh(cmd, timeout=30.0, name=None):
    global CALLNO
    CALLNO += 1
    pos = os.path.getsize(SER) if os.path.exists(SER) else 0
    send_chunked('\r')
    time.sleep(0.2)
    send_chunked(cmd + '\r')
    marker = ('ZZP214_%d_%d' % (os.getpid(), CALLNO)).encode()
    send_chunked('echo ' + marker.decode() + '\r')
    t0 = time.time()
    buf = b''
    while time.time() - t0 < timeout:
        time.sleep(0.15)
        try:
            with open(SER, 'rb') as f:
                f.seek(pos)
                buf = f.read()
        except FileNotFoundError:
            pass
        if re.search(rb'(?m)^' + marker + rb'\r?$', buf):
            break
    time.sleep(0.3)
    text = buf.decode('utf-8', 'replace')
    if name:
        with open(logpath(name), 'w') as f:
            f.write(text)
    return text

def ps(cmd, timeout=90):
    p = subprocess.run([POWERSHELL, '-NoProfile', '-Command', cmd],
                       capture_output=True, text=True, timeout=timeout)
    return (p.stdout or '') + (p.stderr or '')

def parse_bbh(text):
    out = []
    for m in re.finditer(r'bbh_cnt\[(\d)\]\s+(rc=\d+.*?flshpkts=\d+)', text):
        out.append(f'[{m.group(1)}] ' + m.group(2))
    seen = set(); res = []
    for x in out:
        if x not in seen:
            seen.add(x); res.append(x)
    return res

def pktmon_summary(tag_file):
    wsl = '/mnt/c/temp/m8-e3/' + tag_file + '.txt'
    if not os.path.exists(wsl):
        return f'missing {wsl}'
    raw = open(wsl, 'rb').read()
    try:
        txt = raw.decode('utf-16')
    except Exception:
        txt = raw.decode('utf-8', 'replace')
    lines = txt.splitlines()
    blocks = []; cur = None
    for ln in lines:
        if ln.startswith('['):
            if cur is not None: blocks.append(cur)
            cur = [ln]
        elif cur is not None:
            cur.append(ln)
    if cur is not None: blocks.append(cur)
    test_tx = test_rx = 0
    rewrites = []
    any_rewrite = []
    for b in blocks:
        h = b[0]; body = '\n'.join(b[1:])
        d = re.search(r'方向 (Rx|Tx)', h)
        direction = d.group(1) if d else '?'
        mac = re.search(r'([0-9A-F]{2}(?:-[0-9A-F]{2}){5}) > ([0-9A-F]{2}(?:-[0-9A-F]{2}){5})', body)
        if mac and mac.group(1) == '00-E0-1A-5C-24-A6' and mac.group(2) == '20-78-52-C9-7D-3C':
            any_rewrite.append((direction, h.split(']')[0][1:], body[:350]))
        udp = re.search(r'(\d+\.\d+\.\d+\.\d+)\.(\d+) > (\d+\.\d+\.\d+\.\d+)\.(\d+): UDP', body)
        if not udp: continue
        if udp.group(2) == '12352' and udp.group(4) == '54332':
            if direction == 'Tx': test_tx += 1
            elif direction == 'Rx': test_rx += 1
            if mac and mac.group(1) == '00-E0-1A-5C-24-A6' and mac.group(2) == '20-78-52-C9-7D-3C':
                rewrites.append((direction, body[:350]))
    out = [f'capture file: {tag_file}.txt  lines={len(lines)} blocks={len(blocks)}',
           f'test frames UDP 12352->54332: Tx(layer hits)={test_tx} Rx(layer hits)={test_rx}',
           f'rewritten L2 frames DA 00-E0-1A-5C-24-A6 SA 20-78-52-C9-7D-3C: total={len(any_rewrite)} (test_udp={len(rewrites)})']
    for r in any_rewrite[:10]:
        out.append('  REWRITE: ' + r[2].replace('\n', ' | ')[:320])
    return '\n'.join(out)

def main():
    res = []
    def note(s):
        print(s, flush=True); res.append(s)
    # bootcheck
    sh('export PS1="root@p214:$ "', 15, 'prompt')
    sh("uname -r; cat /proc/cmdline; dmesg | grep -E 'p214|p213|loaded|txflow prefill|sfp_dp: (flow0|init done)' | tail -25; grep -E 'xrdp_m3_probe|e5_|def_flow|ffc|tx_qos|lport_ports|nd_lport_mask' /etc/modules.d/60-xrdp-m3 | tail -5; ls /sys/kernel/debug/xrdp_m3", 30, 'bootcheck')
    sh('ip link set m3sfp0 up 2>/dev/null; sleep 2; echo SFP=$(cat /sys/class/net/m3sfp0/carrier 2>/dev/null) LAN0=$(cat /sys/class/net/m3lan0/carrier 2>/dev/null) M4=$(cat /sys/class/net/m3lan4/carrier 2>/dev/null); grep br-lan /proc/net/arp; cat /proc/net/dev; cat /proc/interrupts | grep -E "xrdp_m3| 36:| 39:| 40:| 52:| 53:| 54:"', 30, 'hostbase')
    sh("cat /sys/kernel/debug/xrdp_m3/bbh_cnt; echo ===TXFLOW; cat /sys/kernel/debug/xrdp_m3/txflow_dump; echo ===M2FC; cat /sys/kernel/debug/xrdp_m3/m2_fc | head -30; echo ===M2REASON; cat /sys/kernel/debug/xrdp_m3/m2_reason | head -20; echo ===NATC; cat /sys/kernel/debug/xrdp_m3/m2_natc | grep -E 'state:|read:'; echo ===RNR; cat /sys/kernel/debug/xrdp_m3/rnr_dmem | head -8", 35, 'baseline.txt')
    base_txt = open(logpath('baseline.txt')).read()
    base_bbh = parse_bbh(base_txt)
    note('BASE_BBH: ' + ' | '.join(base_bbh))
    m = re.search(r'===TXFLOW\n(.*?)===M2FC', base_txt, re.S)
    if m:
        txb = [l.strip() for l in m.group(1).splitlines() if l.strip()]
        note('BASE_TXFLOW: ' + ' | '.join(txb[:12])[:600])
    # add key (in_vport=0)
    sh("echo 'addfwd ds 192.168.1.101 10.0.0.2 12352 54332 17 0 2' > /sys/kernel/debug/xrdp_m3/m2_natc; cat /sys/kernel/debug/xrdp_m3/m2_natc | grep -E 'state:|decoded|read:'", 25, 'add.txt')
    addtxt = open(logpath('add.txt')).read()
    note('ADD: ' + ' / '.join([l.strip() for l in addtxt.splitlines() if 'state:' in l or 'decoded' in l][:3])[:600])
    # capture + send (if27 .101:12352 -> 10.0.0.2:54332)
    cap_tag = f'p214-{v}'
    host = ps(f"& '{PS1}' -Idx 27 -SrcIp '192.168.1.101' -SrcPort 12352 -DstPort 54332 -Tag '{cap_tag}'", 90)
    open(logpath('send.txt'), 'w').write(host)
    note('SEND: ' + ' | '.join(host.strip().splitlines()[-5:])[:400])
    sh("cat /sys/kernel/debug/xrdp_m3/bbh_cnt", 25, 'bbh-send.txt')
    note('IMM_BBH: ' + ' | '.join(parse_bbh(open(logpath('bbh-send.txt')).read())))
    # poll hit up to 320s
    hit = None; t0 = time.time(); poll_log = []
    while time.time() - t0 < 330:
        txt = sh("cat /sys/kernel/debug/xrdp_m3/m2_natc | grep -E 'state:|read:'; uptime", 25, 'poll-tmp.txt')
        el = int(time.time() - t0)
        m = re.search(r'hit=(\d+)', txt)
        h = int(m.group(1)) if m else None
        poll_log.append(f'[{el:3d}s] hit={h}')
        print(f'  poll {el}s hit={h}', flush=True)
        if h is not None and h >= 30:
            hit = h; break
        time.sleep(15)
    open(logpath('natc-wait.txt'), 'w').write('\n'.join(poll_log) + '\n--- last ---\n' + txt)
    note(f'HIT={hit} elapsed={int(time.time()-t0)}s')
    # read at hit
    sh("cat /sys/kernel/debug/xrdp_m3/bbh_cnt", 25, 'bbh-hit.txt')
    note('HIT_BBH: ' + ' | '.join(parse_bbh(open(logpath('bbh-hit.txt')).read())))
    # wait >=360s after hit (or after timeout)
    time.sleep(365)
    # post reads
    sh("cat /sys/kernel/debug/xrdp_m3/m2_natc | grep -E 'state:|read:|decoded'; echo ===TXFLOW; cat /sys/kernel/debug/xrdp_m3/txflow_dump; echo ===RNR; cat /sys/kernel/debug/xrdp_m3/rnr_dmem; echo ===BBH; cat /sys/kernel/debug/xrdp_m3/bbh_cnt; echo ===M2FC; cat /sys/kernel/debug/xrdp_m3/m2_fc | head -30; echo ===M2REASON; cat /sys/kernel/debug/xrdp_m3/m2_reason | head -20; echo ===DEV; grep -E 'm3lan0|m3lan1|m3lan4|m3sfp0|br-lan' /proc/net/dev; echo ===DMESG; dmesg | tail -25; uptime", 40, 'post.txt')
    posttxt = open(logpath('post.txt')).read()
    for sec in ('TXFLOW','RNR','BBH'):
        m = re.search(r'===%s\n(.*?)===' % sec, posttxt, re.S)
        if m and sec == 'BBH':
            note('POST_BBH: ' + ' | '.join(parse_bbh(m.group(1))))
        if m and sec == 'TXFLOW':
            lines = [l.strip() for l in m.group(1).splitlines() if l.strip()]
            note('POST_TXFLOW: ' + ' | '.join(lines[:20])[:900])
        if m and sec == 'RNR':
            r = m.group(1)
            mm = re.search(r'dmem core=4 addr=0x1fc0 len=34: (.*)', r)
            if mm: note('POST_RNR_1FC0: ' + mm.group(1)[:200])
    m = re.search(r'===RNR\n(.*?)===BBH', posttxt, re.S)
    if m:
        open(logpath('rnr-post.txt'), 'w').write(m.group(1))
    m = re.search(r'===TXFLOW\n(.*?)===RNR', posttxt, re.S)
    if m:
        open(logpath('txflow-post.txt'), 'w').write(m.group(1))
    for pat, name in [(r'm2_natc read:.*', 'natc-read-post.txt'), (r'm2_reason.*', 'm2reason-post.txt')]:
        found = [l.strip() for l in posttxt.splitlines() if re.search(pat, l)]
        open(logpath(name), 'w').write('\n'.join(found) + '\n')
        note(name + ': ' + ' | '.join(found[:6])[:700])
    # pktmon summary
    summ = pktmon_summary(cap_tag)
    open(logpath('capture-summary.txt'), 'w').write(summ + '\n')
    note(summ.replace('\n', ' ; ')[:900])
    # cleanup
    sh("echo del > /sys/kernel/debug/xrdp_m3/m2_natc; cat /sys/kernel/debug/xrdp_m3/m2_natc | grep -E 'state:|read:'", 25, 'cleanup.txt')
    hclean = ps("Remove-NetRoute -DestinationPrefix '10.0.0.2/32' -InterfaceIndex 27 -Confirm:$false -ErrorAction SilentlyContinue; Remove-NetNeighbor -InterfaceIndex 27 -IPAddress '192.168.1.77' -Confirm:$false -ErrorAction SilentlyContinue; Get-NetAdapter -InterfaceIndex 12,14,20,27 | Format-Table ifIndex,Status,LinkSpeed,MacAddress -AutoSize; Get-NetIPAddress -InterfaceIndex 12,14,20,27 -AddressFamily IPv4 | Sort-Object InterfaceIndex | Format-Table InterfaceIndex,IPAddress,PrefixLength,AddressState -AutoSize", 60)
    open(logpath('host-cleanup.txt'), 'w').write(hclean)
    post = sh("uname -r; cat /proc/cmdline; lsmod | grep xrdp; cat /proc/interrupts | grep -E 'xrdp_m3| 36:| 39:| 40:| 52:| 53:| 54:'; n=$(dmesg | grep -ciE 'Oops|BUG:|WARNING:|Call Trace|panic'); echo OOPSLIKE=$n; uptime", 25, 'postcheck.txt')
    note('POSTCHECK: ' + ' | '.join(post.strip().splitlines()[-6:])[:500])
    open(logpath('summary.txt'), 'w').write('\n'.join(res) + '\n')

if __name__ == '__main__':
    main()
