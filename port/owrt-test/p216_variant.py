#!/usr/bin/env python3
# p216 E5 queue / e5_dump_pb / common-tail matrix test (board already booted with TAG=p216<V>)
# Usage: python3 p216_variant.py <A|Q0c|Q1|Q2|SPD|P>
import os, re, sys, time, subprocess, threading

v = sys.argv[1]
LOGDIR = '/home/enthlinn/BGW320/port/owrt-test/logs'
SER = '/mnt/c/temp/serial.log'
SIN = '/mnt/c/temp/serial.in'
PS1 = r"C:\temp\m8-e3\p216-maxtest.ps1"
POWERSHELL = '/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe'
CALLNO = 0

def logpath(name):
    n = name
    if n.startswith(v + '-'):
        n = n[len(v)+1:]
    if n.endswith('.txt'):
        n = n[:-4]
    return os.path.join(LOGDIR, f'p216-{v}-{n}.txt')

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
    marker = ('ZZP216_%d_%d' % (os.getpid(), CALLNO)).encode()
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

def section(text, name):
    m = re.search(r'===' + name + r'\r?\n(.*?)(?=\r?\n===|\Z)', text, re.S)
    return m.group(1) if m else ''

def parse_1bf8(text):
    res = []
    for m in re.finditer(r'dmem core=(\d+) addr=0x1bf8 len=3: ([0-9a-f]{2} [0-9a-f]{2} [0-9a-f]{2})', text):
        res.append(f'core{m.group(1)}=[{m.group(2)}]')
    return res

def parse_23a0(text):
    res = []
    for m in re.finditer(r'dmem core=(\d+) addr=0x23a0 len=\d+: ([0-9a-f ]+)', text):
        res.append(f'core{m.group(1)}=[' + ' '.join(m.group(2).split()) + ']')
    return res

def parse_natc(text):
    m = re.search(r'm2_natc read: idx=(\d+) .*?hit=(\d+) bytes=(\d+) control_raw=(0x[0-9a-fA-F]+)', text)
    return m.groups() if m else None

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
    sh('export PS1="root@p216:$ "', 15, 'prompt')
    boot = sh("uname -r; cat /proc/cmdline; dmesg | grep -E 'p216|loaded|e5_queue' | tail -30", 40, 'bootcheck')
    ov = sh("grep -E 'xrdp_m3_probe|e5_|lport_ports|nd_lport_mask|def_flow_mode' /etc/modules.d/60-xrdp-m3 | tail -8", 30, 'overlay')
    dboot = sh("dmesg | grep -E 'm2_fc cfg|e5_queue=|flow58|tx_flow_idx|m2_natc addfwd' | tail -15", 30, 'dmesg-boot')
    note('BOOT: ' + ' | '.join([l.strip() for l in boot.splitlines() if ('p216' in l or '6.18' in l or 'loaded' in l or 'e5_queue' in l)])[:1500])
    for l in dboot.splitlines():
        if 'm2_fc cfg' in l or 'e5_queue=' in l or 'm2_natc addfwd' in l:
            note('DBOOT: ' + l.strip()[:1000])
    sh('ip link set m3sfp0 up 2>/dev/null; sleep 2; cat /sys/class/net/m3sfp0/carrier; cat /sys/class/net/m3lan4/carrier; grep br-lan /proc/net/arp; cat /proc/interrupts | grep -E " 36:"', 30, 'links.txt')
    # baseline
    base = sh("cat /sys/kernel/debug/xrdp_m3/bbh_cnt; echo ===TXFLOW; cat /sys/kernel/debug/xrdp_m3/txflow_dump; echo ===M2FC; cat /sys/kernel/debug/xrdp_m3/m2_fc; echo ===RNR; cat /sys/kernel/debug/xrdp_m3/rnr_dmem; echo ===DEV; grep -E 'm3lan0|m3lan1|m3lan4|m3sfp0|br-lan' /proc/net/dev; echo ===END", 50, 'baseline.txt')
    open(logpath('baseline-m2fc.txt'), 'w').write(section(base, 'M2FC'))
    open(logpath('baseline-rnr.txt'), 'w').write(section(base, 'RNR'))
    open(logpath('baseline-txflow.txt'), 'w').write(section(base, 'TXFLOW'))
    base_bbh = parse_bbh(base)
    note('BASE_BBH: ' + ' | '.join(base_bbh))
    bpb = sh("cat /sys/kernel/debug/xrdp_m3/e5_dump_pb", 45, 'baseline-e5-dump.txt')
    bl = [l.strip() for l in bpb.splitlines() if l.strip()]
    note('BASEPB lines=%d: ' % len(bl) + ' | '.join(bl[:5])[:900])
    base1 = parse_1bf8(base)
    note('BASE_1BF8: ' + ' | '.join(base1))
    base23 = parse_23a0(base)
    note('BASE_23A0: ' + ' | '.join(base23))
    m = re.search(r'm2_fc cfg: (.*)', base)
    if m: note('BASECFG: ' + m.group(1).strip()[:700])
    # add key
    add = sh("echo 'addfwd ds 192.168.1.101 10.0.0.2 12352 54332 17 0 2' > /sys/kernel/debug/xrdp_m3/m2_natc; cat /sys/kernel/debug/xrdp_m3/m2_natc | grep -E 'state:|decoded|read:'", 30, 'add.txt')
    addlog = sh("dmesg | grep -E 'm2_natc addfwd|flow58|tx_flow_idx|queue_byte24' | tail -4", 30, 'dmesg-add.txt')
    note('ADD: ' + ' / '.join([l.strip() for l in add.splitlines() if 'state:' in l or 'decoded' in l or 'read:' in l][:4])[:700])
    for l in addlog.splitlines():
        if 'addfwd' in l or 'flow58' in l or 'tx_flow_idx' in l:
            note('ADDLOG: ' + l.strip()[:950])
    qm = re.search(r'e5_queue_req=(\S+) queue_byte24=(\S+) flow_tc=(\S+)', addlog)
    if qm:
        note('QUEUE: e5_queue_req=%s queue_byte24=%s flow_tc=%s' % qm.groups())
    qd = re.search(r'queue_byte24=(\d+) flow58=(\S+) flow59=(\S+) flow_tc=(\d+)', add)
    if qd:
        note('DECODEDQ: queue_byte24=%s flow58=%s flow59=%s flow_tc=%s' % qd.groups())
    # capture + send (if27 .101:12352 -> 10.0.0.2:54332)
    cap_tag = f'p216-{v}'
    host_box = {}
    def do_host():
        try:
            host_box['out'] = ps(f"& '{PS1}' -Idx 27 -SrcIp '192.168.1.101' -SrcPort 12352 -DstPort 54332 -Tag '{cap_tag}'", 180)
        except Exception as e:
            host_box['out'] = f'PS1_ERROR: {e}'
    th = threading.Thread(target=do_host, daemon=True)
    send_t = time.time(); t0 = send_t
    th.start()
    time.sleep(4.0)   # let PS1 start capture and send
    # poll hit while PS1 capture is running: every 1.5s up to 90s; dump e5_dump_pb immediately on hit
    hit = None; bytes_ = None; poll_log = []; hit_time = None; txt = ''
    while time.time() - t0 < 90:
        txt = sh("cat /sys/kernel/debug/xrdp_m3/m2_natc | grep -E 'read:'; uptime", 20, 'poll-tmp.txt')
        el = int(time.time() - t0)
        n = parse_natc(txt)
        h = int(n[1]) if n else None
        b = int(n[2]) if n else None
        poll_log.append(f'[{el:3d}s] hit={h} bytes={b}')
        print(f'  poll {el}s hit={h} bytes={b}', flush=True)
        if h is not None and h >= 30:
            hit, bytes_ = h, b; hit_time = time.time(); break
        time.sleep(1.5)
    if hit_time is None:
        hit_time = time.time()
    # IMMEDIATE e5_dump_pb right after hit observed (before 15s settle)
    if hit is not None:
        ih = sh("cat /sys/kernel/debug/xrdp_m3/e5_dump_pb", 35, 'e5-dump-hit-cat.txt')
        ih_lines = [l.strip() for l in ih.splitlines() if l.strip()]
        for l in ih_lines[:6]:
            note('PBHIT: ' + l[:950])
        ih42 = sh("echo '4 2' > /sys/kernel/debug/xrdp_m3/e5_dump_pb; sleep 0.2; dmesg | grep e5_dump_pb | tail -12", 30, 'e5-dump-hit-42.txt')
        c_h42 = 0
        for l in ih42.splitlines():
            if 'e5_dump_pb:' in l and 'root@' not in l and 'echo ' not in l:
                if c_h42 < 8:
                    note('PBHIT42: ' + l.strip()[:950])
                c_h42 += 1
        note('PBHIT42_MATCH=%d' % c_h42)
        sh("cat /sys/kernel/debug/xrdp_m3/bbh_cnt", 20, 'bbh-hit-immediate.txt')
        note('HIT_IMM_BBH: ' + ' | '.join(parse_bbh(open(logpath('bbh-hit-immediate.txt')).read())))
    th.join(timeout=120)
    host = host_box.get('out', '')
    open(logpath('send.txt'), 'w').write(host)
    note('SEND: ' + ' | '.join(host.strip().splitlines()[-5:])[:400])
    sh("cat /sys/kernel/debug/xrdp_m3/bbh_cnt", 25, 'bbh-send.txt')
    note('IMM_BBH: ' + ' | '.join(parse_bbh(open(logpath('bbh-send.txt')).read())))
    while time.time() - send_t < 15.5:
        time.sleep(0.5)
    open(logpath('natc-wait.txt'), 'w').write('\n'.join(poll_log) + '\n--- last ---\n' + txt)
    conf = sh("cat /sys/kernel/debug/xrdp_m3/m2_natc | grep -E 'state:|read:|decoded'", 25, 'natc-hit.txt')
    hb = sh("cat /sys/kernel/debug/xrdp_m3/bbh_cnt", 25, 'bbh-hit.txt')
    nconf = parse_natc(conf)
    note(f'HIT={hit} bytes={bytes_} elapsed={int(hit_time-t0)}s CONFIRM=' + (f'hit={nconf[1]} bytes={nconf[2]}' if nconf else 'none'))
    for l in conf.splitlines():
        if 'read:' in l or 'decoded' in l:
            note('HITLINE: ' + l.strip()[:950])
    note('HIT_BBH: ' + ' | '.join(parse_bbh(hb)))
    # P216-2 e5_dump_pb: cat scan -> select 4 2 -> cat selected -> echo scan
    pb = sh("cat /sys/kernel/debug/xrdp_m3/e5_dump_pb", 45, 'e5-dump-cat.txt')
    pbl = [l.strip() for l in pb.splitlines() if l.strip()]
    note('PBCAT lines=%d' % len(pbl))
    for l in pbl[:8]:
        note('PBCAT: ' + l[:900])
    pb42 = sh("echo '4 2' > /sys/kernel/debug/xrdp_m3/e5_dump_pb; sleep 0.4; dmesg | tail -40", 35, 'e5-dump-42.txt')
    c42 = 0
    for l in pb42.splitlines():
        if 'e5_dump_pb:' in l and 'root@' not in l and 'echo ' not in l:
            if c42 < 8:
                note('PB42: ' + l.strip()[:950])
            c42 += 1
    note('PB42_MATCH=%d' % c42)
    pb2 = sh("cat /sys/kernel/debug/xrdp_m3/e5_dump_pb", 45, 'e5-dump-selected.txt')
    for l in [x.strip() for x in pb2.splitlines() if x.strip()][:8]:
        note('PBSEL: ' + l[:950])
    # select every active buffer found in the initial scan and capture detail (res0..7 + ctx[0..59])
    act = []
    for l in pbl:
        m = re.search(r'e5_dump_pb: core=(\d+) buf=(\d+) ', l)
        if m and (m.group(1), m.group(2)) not in act:
            act.append((m.group(1), m.group(2)))
    note('PB_ACTIVE=' + ','.join(f'{c}/{b}' for c, b in act))
    for c, b in act[:4]:
        pbd = sh(f"echo '{c} {b}' > /sys/kernel/debug/xrdp_m3/e5_dump_pb; sleep 0.3; dmesg | grep e5_dump_pb | tail -6", 30, f'e5-dump-c{c}b{b}-dmesg.txt')
        for l in pbd.splitlines():
            if 'e5_dump_pb:' in l and 'root@' not in l:
                note(f'PBACT{c}/{b}: ' + l.strip()[:950])
        pbc = sh("cat /sys/kernel/debug/xrdp_m3/e5_dump_pb", 35, f'e5-dump-c{c}b{b}-cat.txt')
        for l in [x.strip() for x in pbc.splitlines() if x.strip()][:8]:
            note(f'PBACTCAT{c}/{b}: ' + l[:950])
    pbs = sh("echo scan > /sys/kernel/debug/xrdp_m3/e5_dump_pb; sleep 0.5; dmesg | tail -200", 55, 'e5-dump-scan-dmesg.txt')
    cs = 0
    for l in pbs.splitlines():
        if 'e5_dump' in l or ('xrdp_m3' in l and ('W0' in l or 'res2' in l or 'ctx' in l or 'buf' in l)):
            if cs < 10:
                note('PBSCAN: ' + l.strip()[:950])
            cs += 1
    note('PBSCAN_MATCH=%d' % cs)
    # short post-hit settle (pktmon capture is 20s) then re-check NATC/BBH
    time.sleep(8)
    ph = sh("cat /sys/kernel/debug/xrdp_m3/m2_natc | grep -E 'read:'; cat /sys/kernel/debug/xrdp_m3/bbh_cnt", 25, 'natc-postwait.txt')
    nph = parse_natc(ph)
    note('POSTWAIT_NATC: ' + (f'hit={nph[1]} bytes={nph[2]}' if nph else 'none'))
    note('POSTWAIT_BBH: ' + ' | '.join(parse_bbh(ph)))
    # post reads
    p1 = sh("cat /sys/kernel/debug/xrdp_m3/m2_natc | grep -E 'state:|read:|decoded'; echo ===TXFLOW; cat /sys/kernel/debug/xrdp_m3/txflow_dump; echo ===RNR; cat /sys/kernel/debug/xrdp_m3/rnr_dmem; echo ===BBH; cat /sys/kernel/debug/xrdp_m3/bbh_cnt", 45, 'post1.txt')
    p2 = sh("cat /sys/kernel/debug/xrdp_m3/m2_fc; echo ===DEV; grep -E 'm3lan0|m3lan1|m3lan4|m3sfp0|br-lan' /proc/net/dev; echo ===DM; dmesg | grep -E 'p216|e5_dump|e5_queue|flow58|tx_flow_idx|Oops|BUG:|Call Trace|panic' | tail -50; uptime", 45, 'post2.txt')
    post = p1 + '\n' + p2
    open(logpath('post.txt'), 'w').write(post)
    open(logpath('post-txflow.txt'), 'w').write(section(p1, 'TXFLOW'))
    open(logpath('post-rnr.txt'), 'w').write(section(p1, 'RNR'))
    open(logpath('post-m2fc.txt'), 'w').write(p2.split('===DEV')[0])
    n = parse_natc(p1)
    note('POST_NATC: ' + (f'idx={n[0]} hit={n[1]} bytes={n[2]} control_raw={n[3]}' if n else 'none'))
    note('POST_BBH: ' + ' | '.join(parse_bbh(p1)))
    note('POST_1BF8: ' + ' | '.join(parse_1bf8(p1)))
    note('POST_23A0: ' + ' | '.join(parse_23a0(p1)))
    mm = re.search(r'm2_reason total=(\d+) flow\(r2\)=(\d+) unknown_sa\(r16\)=(\d+) ip_flow_miss\(r41\)=(\d+)', p2)
    if mm: note('POST_REASON: ' + ' | '.join(mm.groups()))
    for l in p2.splitlines():
        if 'm2_fc cfg' in l: note('POSTCFG: ' + l.strip()[:800])
    dev = [l.strip() for l in p2.splitlines() if re.match(r'\s*(m3lan0|m3lan1|m3lan4|m3sfp0|br-lan):', l)]
    note('DEV: ' + ' ; '.join(dev)[:800])
    # pktmon summary
    summ = pktmon_summary(cap_tag)
    open(logpath('capture-summary.txt'), 'w').write(summ + '\n')
    note(summ.replace('\n', ' ; ')[:900])
    # cleanup
    sh("echo del > /sys/kernel/debug/xrdp_m3/m2_natc; cat /sys/kernel/debug/xrdp_m3/m2_natc | grep -E 'state:|read:'", 25, 'cleanup.txt')
    hclean = ps("Remove-NetRoute -DestinationPrefix '10.0.0.2/32' -InterfaceIndex 27 -Confirm:$false -ErrorAction SilentlyContinue; Remove-NetNeighbor -InterfaceIndex 27 -IPAddress '192.168.1.77' -Confirm:$false -ErrorAction SilentlyContinue; Get-NetAdapter -InterfaceIndex 12,14,20,27 | Format-Table ifIndex,Status,LinkSpeed,MacAddress -AutoSize; Get-NetIPAddress -InterfaceIndex 12,14,20,27 -AddressFamily IPv4 | Sort-Object InterfaceIndex | Format-Table InterfaceIndex,IPAddress,PrefixLength,AddressState -AutoSize", 60)
    open(logpath('host-cleanup.txt'), 'w').write(hclean)
    postck = sh("uname -r; cat /proc/cmdline; lsmod | grep xrdp; cat /proc/interrupts | grep -E 'xrdp_m3| 36:'; n=$(dmesg | grep -ciE 'Oops|BUG:|WARNING:|Call Trace|panic'); echo OOPSLIKE=$n; uptime", 30, 'postcheck.txt')
    note('POSTCHECK: ' + ' | '.join(postck.strip().splitlines()[-6:])[:600])
    sh("dmesg | grep -E 'Oops|BUG:|WARNING:|Call Trace|panic' | tail -12", 25, 'dmesg-warn.txt')
    open(logpath('summary.txt'), 'w').write('\n'.join(res) + '\n')

if __name__ == '__main__':
    main()
