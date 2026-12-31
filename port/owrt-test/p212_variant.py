#!/usr/bin/env python3
# p212 E5 overlay variant test: assumes board is already booted with variant.
# Usage: python3 p212_variant.py <d0|b|c|d1>
import os, re, sys, time, subprocess, codecs

tag = sys.argv[1]
TAG = 'p212' + tag
LOGDIR = '/home/enthlinn/BGW320/port/owrt-test/logs'
SER = '/mnt/c/temp/serial.log'
SIN = '/mnt/c/temp/serial.in'
PS1 = r"C:\temp\m8-e3\p210-maxtest.ps1"
POWERSHELL = '/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe'
CALLNO = 0

def logpath(name):
    n = name
    if n.startswith(tag + '-'):
        n = n[len(tag)+1:]
    if not n.endswith('.txt'):
        n += '.txt'
    return os.path.join(LOGDIR, f'p212-{tag}-{n}')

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

def sh(cmd, timeout=25.0, name=None):
    global CALLNO
    CALLNO += 1
    pos = os.path.getsize(SER) if os.path.exists(SER) else 0
    send_chunked('\r')
    time.sleep(0.2)
    send_chunked(cmd + '\r')
    marker = ('ZZP212_%d_%d' % (os.getpid(), CALLNO)).encode()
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

def ps(cmd, timeout=60):
    p = subprocess.run([POWERSHELL, '-NoProfile', '-Command', cmd],
                       capture_output=True, text=True, timeout=timeout)
    return (p.stdout or '') + (p.stderr or '')

def parse_bbh(text):
    out = []
    for m in re.finditer(r'bbh_cnt\[(\d)\]\s+(rc=\d+.*?flshpkts=\d+)', text):
        out.append(f'[{m.group(1)}] ' + m.group(2))
    # dedupe preserving order
    seen = set()
    res = []
    for x in out:
        if x not in seen:
            seen.add(x); res.append(x)
    return res[:5]
    return out

def parse_dev(text):
    res = {}
    for ln in text.splitlines():
        m = re.match(r'\s*([a-z0-9]+):\s*(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+(.*)', ln)
        if m and m.group(1) in ('m3lan0','m3lan1','m3lan4','m3sfp0','br-lan'):
            res[m.group(1)] = m.group(10).strip()
    return res

def pktmon_summary(tag_file):
    etl = r'C:\temp\m8-e3' + '\\' + tag_file + '.txt'
    wsl = '/mnt/c/temp/m8-e3/' + tag_file + '.txt'
    if not os.path.exists(wsl):
        return f'missing {wsl}'
    raw = open(wsl, 'rb').read()
    try:
        txt = raw.decode('utf-16')
    except Exception:
        txt = raw.decode('utf-8', 'replace')
    lines = txt.splitlines()
    blocks = []
    cur = None
    for ln in lines:
        if ln.startswith('['):
            if cur is not None:
                blocks.append(cur)
            cur = [ln]
        elif cur is not None:
            cur.append(ln)
    if cur is not None:
        blocks.append(cur)
    test_tx = test_rx = 0
    rewrites = []
    l2s = {}
    for b in blocks:
        h = b[0]; body = '\n'.join(b[1:])
        d = re.search(r'方向 (Rx|Tx)', h)
        direction = d.group(1) if d else '?'
        udp = re.search(r'(\d+\.\d+\.\d+\.\d+)\.(\d+) > (\d+\.\d+\.\d+\.\d+)\.(\d+): UDP', body)
        if not udp:
            continue
        if udp.group(2) == '12352' and udp.group(4) == '54332':
            if direction == 'Tx':
                test_tx += 1
            elif direction == 'Rx':
                test_rx += 1
            mac = re.search(r'([0-9A-F]{2}(?:-[0-9A-F]{2}){5}) > ([0-9A-F]{2}(?:-[0-9A-F]{2}){5})', body)
            if mac and mac.group(1) == '00-E0-1A-5C-24-A6' and mac.group(2) == '20-78-52-C9-7D-3C':
                rewrites.append((direction, h.split(']')[0][1:], body[:400]))
    out = [f'capture file: {tag_file}.txt  lines={len(lines)} blocks={len(blocks)}',
           f'test frames UDP 12352->54332: Tx(layer hits)={test_tx} Rx(layer hits)={test_rx}',
           f'rewritten L2 frames DA 00-E0-1A-5C-24-A6 SA 20-78-52-C9-7D-3C: {len(rewrites)}']
    for r in rewrites[:8]:
        out.append('  REWRITE: ' + r[2].replace('\n', ' | ')[:350])
    return '\n'.join(out)

def main():
    res_lines = []
    def note(s):
        print(s, flush=True)
        res_lines.append(s)
    # ensure prompt
    sh('export PS1="root@p212:$ "', 15, f'{tag}-prompt.txt')
    # verify boot + config
    txt = sh("uname -r; cat /proc/cmdline; dmesg | grep -E 'loaded|p211|p212|e5_|sfp_dp|bbh_cnt' | tail -25; grep -E 'lport_ports|nd_lport_mask|e5_|sfp_|def_flow|ffc|tx_qos' /etc/modules.d/60-xrdp-m3", 30, f'{tag}-bootcheck.txt')
    note('BOOTCHECK saved')
    sh('ip link set m3sfp0 up 2>/dev/null; sleep 2; echo SFP=$(cat /sys/class/net/m3sfp0/carrier 2>/dev/null) LAN0=$(cat /sys/class/net/m3lan0/carrier 2>/dev/null) M4=$(cat /sys/class/net/m3lan4/carrier 2>/dev/null); grep br-lan /proc/net/arp; cat /proc/net/dev; cat /proc/interrupts | grep -E "xrdp_m3| 36:| 39:| 40:| 52:| 53:| 54:"', 30, f'{tag}-hostbase.txt')
    # baseline
    sh("cat /sys/kernel/debug/xrdp_m3/bbh_cnt; echo ===M2FC; cat /sys/kernel/debug/xrdp_m3/m2_fc | head -40; echo ===M2REASON; cat /sys/kernel/debug/xrdp_m3/m2_reason | head -30; echo ===NATC; cat /sys/kernel/debug/xrdp_m3/m2_natc | grep -E 'state:|read:'", 30, f'{tag}-baseline.txt')
    base_bbh = parse_bbh(open(logpath(f'{tag}-baseline.txt')).read())
    note('BASE_BBH: ' + ' | '.join(base_bbh))
    # add key
    addcmd = "echo 'addfwd ds 192.168.1.101 10.0.0.2 12352 54332 17 0 2' > /sys/kernel/debug/xrdp_m3/m2_natc; cat /sys/kernel/debug/xrdp_m3/m2_natc | grep -E 'state:|decoded|key|read:'"
    sh(addcmd, 25, f'{tag}-add.txt')
    addtxt = open(logpath(f'{tag}-add.txt')).read()
    note('ADD: ' + ' / '.join([l.strip() for l in addtxt.splitlines() if 'state:' in l or 'decoded' in l][:3])[:500])
    # host capture+send (if27 .101:12352 -> 10.0.0.2:54332; same as p210-maxtest)
    cap_tag = f'p212-{tag}'
    host = ps(f"& '{PS1}' -Idx 27 -SrcIp '192.168.1.101' -SrcPort 12352 -DstPort 54332 -Tag '{cap_tag}'", 90)
    open(logpath(f'{tag}-send.txt'), 'w').write(host)
    note('SEND done; host output tail: ' + ' | '.join(host.strip().splitlines()[-6:])[:500])
    # immediate bbh after send (tight window)
    sh("cat /sys/kernel/debug/xrdp_m3/bbh_cnt", 25, f'{tag}-bbh-send.txt')
    imm_bbh = parse_bbh(open(logpath(f'{tag}-bbh-send.txt')).read())
    note('IMM_BBH: ' + ' | '.join(imm_bbh))
    # poll hit
    hit = None
    t0 = time.time()
    poll_log = []
    while time.time() - t0 < 280:
        txt = sh("cat /sys/kernel/debug/xrdp_m3/m2_natc | grep -E 'state:|read:'; cat /sys/kernel/debug/xrdp_m3/m2_reason | head -20; uptime", 25, f'{tag}-poll-tmp.txt')
        el = int(time.time() - t0)
        m = re.search(r'hit=(\d+)', txt)
        h = int(m.group(1)) if m else None
        poll_log.append(f'[{el:3d}s] hit={h}')
        print(f'  poll {el}s hit={h}', flush=True)
        if h is not None and h >= 30:
            hit = h
            break
        time.sleep(15)
    open(logpath(f'{tag}-natc-wait.txt'), 'w').write('\n'.join(poll_log) + '\n--- last ---\n' + txt)
    note(f'HIT={hit} elapsed={int(time.time()-t0)}s')
    # read at hit (clears read-clear counters)
    sh("cat /sys/kernel/debug/xrdp_m3/bbh_cnt", 25, f'{tag}-bbh-hit.txt')
    hit_bbh = parse_bbh(open(logpath(f'{tag}-bbh-hit.txt')).read())
    note('HIT_BBH: ' + ' | '.join(hit_bbh))
    # wait >=120s after hit (or after timeout)
    time.sleep(120)
    sh("cat /sys/kernel/debug/xrdp_m3/m2_natc | grep -E 'state:|read:|decoded'; echo ===M2FC; cat /sys/kernel/debug/xrdp_m3/m2_fc | head -40; echo ===M2REASON; cat /sys/kernel/debug/xrdp_m3/m2_reason | head -30; echo ===BBH; cat /sys/kernel/debug/xrdp_m3/bbh_cnt; echo ===DEV; cat /proc/net/dev; echo ===DMESG; dmesg | tail -30; uptime", 30, f'{tag}-post.txt')
    posttxt = open(logpath(f'{tag}-post.txt')).read()
    m = re.search(r'===BBH\n(.*?)===DEV', posttxt, re.S)
    post_bbh = parse_bbh(m.group(1)) if m else []
    note('POST_BBH: ' + ' | '.join(post_bbh))
    # pktmon summary
    summ = pktmon_summary(cap_tag)
    open(logpath(f'{tag}-capture-summary.txt'), 'w').write(summ + '\n')
    note(summ.replace('\n', ' ; ')[:800])
    # cleanup board + host
    sh("echo del > /sys/kernel/debug/xrdp_m3/m2_natc; cat /sys/kernel/debug/xrdp_m3/m2_natc | grep -E 'state:|read:'; grep -E 'm3lan0|m3lan1|m3lan4|m3sfp0|br-lan' /proc/net/dev", 25, f'{tag}-cleanup.txt')
    hclean = ps("Remove-NetRoute -DestinationPrefix '10.0.0.2/32' -InterfaceIndex 27 -Confirm:$false -ErrorAction SilentlyContinue; Remove-NetNeighbor -InterfaceIndex 27 -IPAddress '192.168.1.77' -Confirm:$false -ErrorAction SilentlyContinue; Get-NetAdapter -InterfaceIndex 12,14,20,27 | Format-Table ifIndex,Status,LinkSpeed,MacAddress -AutoSize; Get-NetIPAddress -InterfaceIndex 12,14,20,27 -AddressFamily IPv4 | Sort-Object InterfaceIndex | Format-Table InterfaceIndex,IPAddress,PrefixLength,AddressState -AutoSize", 60)
    open(logpath(f'{tag}-host-cleanup.txt'), 'w').write(hclean)
    post = sh("uname -r; cat /proc/cmdline; lsmod | grep xrdp; cat /proc/interrupts | grep -E 'xrdp_m3| 36:| 39:| 40:| 52:| 53:| 54:'; n=$(dmesg | grep -ciE 'Oops|BUG:|WARNING:|Call Trace|panic'); echo OOPSLIKE=$n; uptime", 25, f'{tag}-postcheck.txt')
    note('POSTCHECK tail: ' + ' | '.join(post.strip().splitlines()[-5:])[:400])
    open(logpath(f'{tag}-summary.txt'), 'w').write('\n'.join(res_lines) + '\n')

if __name__ == '__main__':
    main()
