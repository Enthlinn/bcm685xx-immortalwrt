#!/usr/bin/env python3
# p217 force_ic / TCAM IP_FLOW test (board already booted with TAG=p217<V>)
# Usage: python3 p217_variant.py <f|u|d|p>
import os, re, sys, time, subprocess, threading

v = sys.argv[1]
LOGDIR = '/home/enthlinn/BGW320/port/owrt-test/logs'
SER = '/mnt/c/temp/serial.log'
SIN = '/mnt/c/temp/serial.in'
PS1 = r"C:\temp\m8-e3\p217-send.ps1"
POWERSHELL = '/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe'
CALLNO = 0

def logpath(name):
    n = name
    if n.startswith(v + '-'):
        n = n[len(v)+1:]
    if n.endswith('.txt'):
        n = n[:-4]
    return os.path.join(LOGDIR, f'p217-{v}-{n}.txt')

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
    for i in range(0, len(b), 40):
        send_chunk(b[i:i+40])

def clear_prompt():
    send_chunk(b'\x03\r')
    time.sleep(0.5)
    send_chunk(b'\r')
    time.sleep(0.3)

def sh(cmd, timeout=30.0, name=None):
    global CALLNO
    CALLNO += 1
    if len(cmd) > 220:
        print('WARN long serial cmd len=%d: %s' % (len(cmd), cmd[:80]), flush=True)
    pos = os.path.getsize(SER) if os.path.exists(SER) else 0
    send_chunk(b'\r'); time.sleep(0.2)
    send_chunked(cmd + '\r')
    marker = ('ZZP217_%d_%d' % (os.getpid(), CALLNO)).encode()
    send_chunked('echo ' + marker.decode() + '\r')
    t0 = time.time(); buf = b''
    while time.time() - t0 < timeout:
        time.sleep(0.15)
        try:
            with open(SER, 'rb') as f:
                f.seek(pos); buf = f.read()
        except FileNotFoundError:
            pass
        if re.search(rb'(?m)^' + marker + rb'\r?$', buf):
            break
    time.sleep(0.3)
    text = buf.decode('utf-8', 'replace')
    if name:
        with open(logpath(name), 'w') as f:
            f.write(text)
    if marker not in buf:
        print('WARN serial timeout %.0fs cmd=%s' % (timeout, cmd[:70]), flush=True)
        clear_prompt()
    return text

def ps(cmd, timeout=90):
    p = subprocess.run([POWERSHELL, '-NoProfile', '-Command', cmd],
                       capture_output=True, text=True, timeout=timeout)
    return (p.stdout or '') + (p.stderr or '')

def run_ps1(tag, rounds=1, wait_ms=20000, timeout=180):
    cmd = (f"& '{PS1}' -Idx 14 -SrcIp '192.168.1.171' -SrcPort 12352 -DstPort 54332 "
           f"-Rounds {rounds} -WaitMs {wait_ms} -Tag '{tag}'")
    try:
        return ps(cmd, timeout)
    except Exception as e:
        return f'PS1_ERROR: {e}'

def parse_bbh(text):
    out = []
    for m in re.finditer(r'bbh_cnt\[(\d)\]\s+(rc=\d+.*?flshpkts=\d+)', text):
        x = f'[{m.group(1)}] ' + m.group(2)
        if x not in out: out.append(x)
    return out

def parse_natc(text):
    m = re.search(r'm2_natc read: idx=(\d+) .*?hit=(\d+) bytes=(\d+) control_raw=(0x[0-9a-fA-F]+)', text)
    return m.groups() if m else None

def parse_reason(text):
    d = {}
    m = re.search(r'm2_reason total=(\d+) flow\(r2\)=(\d+) unknown_sa\(r16\)=(\d+) ip_flow_miss\(r41\)=(\d+)', text)
    if m:
        d['total'], d['r2'], d['r16'], d['r41'] = [int(x) for x in m.groups()]
    for n in (2, 12, 16, 17, 41, 42, 56):
        d.setdefault(f'r{n}', 0)
    for x in re.finditer(r'm2_reason\[(\d+)\]=(\d+)', text):
        d['r' + x.group(1)] = int(x.group(2))
    return d

def parse_dev(text):
    out = {}
    for l in text.splitlines():
        m = re.match(r'\s*(m3lan0|m3lan1|m3lan4|m3sfp0|br-lan):\s*(.*)', l)
        if m:
            nums = [int(x) for x in m.group(2).split()[:8]]
            if len(nums) >= 4:
                out[m.group(1)] = {'rxB': nums[0], 'rxP': nums[1], 'rxE': nums[2], 'rxD': nums[3]}
                if len(nums) >= 8:
                    out[m.group(1)].update({'txB': nums[4], 'txP': nums[5], 'txE': nums[6], 'txD': nums[7]})
    return out

def dev_delta(a, b):
    res = []
    for k in ('m3lan0', 'm3lan1', 'm3lan4', 'm3sfp0', 'br-lan'):
        if k in a and k in b:
            res.append(f"{k} rxP+{b[k]['rxP']-a[k]['rxP']} txP+{b[k].get('txP',0)-a[k].get('txP',0)}")
    return ' ; '.join(res)

def parse_ps_stats(text):
    pre = {}; post = {}; other = []
    for l in text.splitlines():
        m = re.match(r'\s*(pre|post) if(\d+) rxU=(\d+) txU=(\d+)', l)
        if m:
            (pre if m.group(1) == 'pre' else post)[int(m.group(2))] = (int(m.group(3)), int(m.group(4)))
        if 'sent_total' in l or 'sent_round' in l:
            other.append(l.strip())
    out = []
    for i in sorted(set(pre) | set(post)):
        if i in pre and i in post:
            out.append(f'if{i} rxU+{post[i][0]-pre[i][0]} txU+{post[i][1]-pre[i][1]}')
    return ' ; '.join(out) + (' ; ' + ' | '.join(other[-2:]) if other else '')

def pktmon_summary(tag):
    wsl = '/mnt/c/temp/m8-e3/' + tag + '.txt'
    if not os.path.exists(wsl):
        return {'text': f'missing {wsl}', 'tx': 0, 'rx': 0, 'rewrite': 0, 'test_rewrite': 0}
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
    rewrites = []; test_rewrites = []
    for b in blocks:
        h = b[0]; body = '\n'.join(b[1:])
        d = re.search(r'方向 (Rx|Tx)', h)
        direction = d.group(1) if d else '?'
        mac = re.search(r'([0-9A-F]{2}(?:-[0-9A-F]{2}){5}) > ([0-9A-F]{2}(?:-[0-9A-F]{2}){5})', body)
        isrew = bool(mac and mac.group(1) == '00-E0-1A-5C-24-A6' and mac.group(2) == '20-78-52-C9-7D-3C')
        if isrew:
            rewrites.append((direction, h.split(']')[0][1:], body[:350]))
        udp = re.search(r'(\d+\.\d+\.\d+\.\d+)\.(\d+) > (\d+\.\d+\.\d+\.\d+)\.(\d+): UDP', body)
        if not udp: continue
        if udp.group(2) == '12352' and udp.group(4) == '54332':
            if direction == 'Tx': test_tx += 1
            elif direction == 'Rx': test_rx += 1
            if isrew:
                test_rewrites.append((direction, body[:350]))
    out = [f'capture file: {tag}.txt lines={len(lines)} blocks={len(blocks)}',
           f'test frames UDP 12352->54332: Tx(layer hits)={test_tx} Rx(layer hits)={test_rx}',
           f'rewritten L2 DA 00-E0-1A-5C-24-A6 SA 20-78-52-C9-7D-3C: total={len(rewrites)} (test_udp={len(test_rewrites)})']
    for r in rewrites[:8]:
        out.append('  REWRITE: [' + r[0] + '] ' + r[2].replace('\n', ' | ')[:320])
    for r in test_rewrites[:5]:
        out.append('  TEST_REWRITE: [' + r[0] + '] ' + r[1].replace('\n', ' | ')[:320])
    return {'text': '\n'.join(out), 'tx': test_tx, 'rx': test_rx,
            'rewrite': len(rewrites), 'test_rewrite': len(test_rewrites)}

def read_m2fc(name):
    return sh("cat /sys/kernel/debug/xrdp_m3/m2_fc", 40, name)

def read_dev(name):
    return sh("grep -E 'm3lan0|m3lan1|m3lan4|m3sfp0|br-lan' /proc/net/dev", 20, name)

def read_bbh(name):
    return sh("cat /sys/kernel/debug/xrdp_m3/bbh_cnt", 25, name)

def read_natc(name):
    return sh("cat /sys/kernel/debug/xrdp_m3/m2_natc | grep -E 'state:|decoded|read:'", 20, name)

def read_tcam(name):
    return sh("cat /sys/kernel/debug/xrdp_m3/tcam_flow | grep -E 'last:|readback|no active'", 20, name)

def main():
    res = []
    def note(s):
        print(s, flush=True); res.append(s)
    # bootcheck
    boot = sh("uname -r; cat /proc/cmdline; echo ===DM; dmesg | grep -E 'p217|force_ic|tcam_flow|tcam auto|loaded' | tail -70", 50, 'bootcheck')
    for l in boot.splitlines():
        if ('6.18' in l or 'root=' in l or 'p217' in l or 'force_ic' in l or 'tcam' in l) and 'echo ' not in l and not l.startswith('root@'):
            note('BOOT: ' + l.strip()[:950])
    ov = sh("grep xrdp_m3_probe /etc/modules.d/60-xrdp-m3", 20, 'overlay')
    for l in ov.splitlines():
        if 'xrdp_m3_probe' in l and 'grep ' not in l:
            note('OVERLAY: ' + l.strip()[:500])
    fic = sh("cat /sys/kernel/debug/xrdp_m3/force_ic", 20, 'force-ic')
    for l in fic.splitlines():
        if 'force_ic readback' in l and 'cat ' not in l:
            note('FORCE_IC: ' + l.strip()[:1200])
    tcf = read_tcam('tcam-base')
    for l in tcf.splitlines():
        if 'last:' in l or 'no active' in l:
            note('TCAM_BASE: ' + l.strip()[:1000])
    base_fc = read_m2fc('m2fc-base')
    base_reason = parse_reason(base_fc)
    note('BASE_REASON: ' + ' '.join(f'{k}={base_reason.get(k,0)}' for k in ('total','r2','r12','r16','r41','r42','r56')))
    for l in base_fc.splitlines():
        if 'm2_fc cfg' in l or ('SYS_CONF' in l and 'core4 ' in l):
            note('BASECFG: ' + l.strip()[:900])
    base_dev_txt = read_dev('dev-base'); base_dev = parse_dev(base_dev_txt)
    note('BASE_DEV: ' + ' ; '.join(f"{k} rxP={v['rxP']} txP={v.get('txP',0)}" for k, v in base_dev.items()))
    base_bbh = parse_bbh(read_bbh('bbh-base'))
    note('BASE_BBH: ' + ' | '.join(base_bbh))
    read_natc('natc-base')
    sh("cat /sys/kernel/debug/xrdp_m3/txflow_dump", 35, 'txflow-base')
    pb0 = sh("cat /sys/kernel/debug/xrdp_m3/e5_dump_pb", 40, 'e5pb-base')
    for l in pb0.splitlines():
        if 'e5_dump_pb:' in l and 'cat ' not in l and 'root@' not in l:
            note('BASEPB: ' + l.strip()[:900])

    # send helper for one test
    def do_send(tag, rounds=1, wait_ms=20000, pre_name='', immediate=True):
        base_d = parse_dev(read_dev(f'{tag}-dev-pre'))
        base_fc_ = read_m2fc(f'{tag}-m2fc-pre')
        base_r = parse_reason(base_fc_)
        base_b = parse_bbh(read_bbh(f'{tag}-bbh-pre'))
        box = {}
        def worker():
            try: box['out'] = run_ps1(tag, rounds, wait_ms)
            except Exception as e: box['out'] = f'PS1_ERROR: {e}'
        th = threading.Thread(target=worker, daemon=True); th.start()
        t0 = time.time()
        if immediate:
            time.sleep(3.2)
            imm_fc = read_m2fc(f'{tag}-m2fc-imm')
            imm_r = parse_reason(imm_fc)
            imm_dev_txt = read_dev(f'{tag}-dev-imm'); imm_dev = parse_dev(imm_dev_txt)
            imm_bbh = parse_bbh(read_bbh(f'{tag}-bbh-imm'))
            read_natc(f'{tag}-natc-imm')
            note(f'{tag}_IMM_REASON: ' + ' '.join(f'{k}={imm_r.get(k,0)}' for k in ('total','r2','r12','r16','r41','r42','r56')))
            note(f'{tag}_IMM_DEV: ' + dev_delta(base_d, imm_dev))
            note(f'{tag}_IMM_BBH: ' + ' | '.join(imm_bbh))
        th.join(timeout=200)
        host = box.get('out', '')
        open(logpath(f'{tag}-host.txt'), 'w').write(host)
        stats = parse_ps_stats(host)
        note(f'{tag}_HOST: ' + stats[:900])
        summ = pktmon_summary(tag)
        open(logpath(f'{tag}-capture-summary.txt'), 'w').write(summ['text'] + '\n')
        note(f'{tag}_PKTMON: ' + summ['text'].replace('\n', ' ; ')[:1100])
        # post (PS1 waited wait_ms after send)
        post_fc = read_m2fc(f'{tag}-m2fc-post')
        post_r = parse_reason(post_fc)
        post_dev_txt = read_dev(f'{tag}-dev-post'); post_dev = parse_dev(post_dev_txt)
        post_bbh = parse_bbh(read_bbh(f'{tag}-bbh-post'))
        natc_txt = read_natc(f'{tag}-natc-post')
        note(f'{tag}_POST_REASON: ' + ' '.join(f'{k}={post_r.get(k,0)}' for k in ('total','r2','r12','r16','r41','r42','r56')))
        note(f'{tag}_POST_DELTA: ' + f"total+{post_r.get('total',0)-base_r.get('total',0)} r2+{post_r.get('r2',0)-base_r.get('r2',0)} r16+{post_r.get('r16',0)-base_r.get('r16',0)} r41+{post_r.get('r41',0)-base_r.get('r41',0)} r56+{post_r.get('r56',0)-base_r.get('r56',0)}")
        note(f'{tag}_POST_DEV: ' + dev_delta(base_d, post_dev))
        note(f'{tag}_POST_BBH: ' + ' | '.join(post_bbh))
        for l in natc_txt.splitlines():
            if 'read:' in l or 'decoded' in l or 'state:' in l:
                note(f'{tag}_NATC: ' + l.strip()[:900])
        return {'tag': tag, 'summ': summ, 'stats': stats, 'base_dev': base_d,
                'imm_dev': locals().get('imm_dev'), 'post_dev': post_dev,
                'base_r': base_r, 'imm_r': locals().get('imm_r'), 'post_r': post_r,
                'host': host}

    if v == 'f':
        r1 = do_send('p217f-r1', rounds=1, wait_ms=20000)
        # second send: 2 more rounds = 60, cumulative 90; wait 20s
        r2 = do_send('p217f-r23', rounds=2, wait_ms=20000)
        # final full post / dmesg
        p_fc = read_m2fc('post-m2fc')
        sh("cat /sys/kernel/debug/xrdp_m3/tcam_flow", 20, 'post-tcam')
        sh("cat /sys/kernel/debug/xrdp_m3/force_ic", 20, 'post-force-ic')
        p_dev_txt = read_dev('post-dev'); p_dev = parse_dev(p_dev_txt)
        p_bbh = parse_bbh(read_bbh('post-bbh'))
        sh("cat /sys/kernel/debug/xrdp_m3/txflow_dump", 35, 'post-txflow')
        sh("cat /sys/kernel/debug/xrdp_m3/e5_dump_pb", 40, 'post-e5pb')
        dm = sh("dmesg | grep -E 'p217|tcam|force_ic|Oops|BUG:|Call Trace|panic' | tail -60", 35, 'post-dmesg')
        for l in dm.splitlines():
            if ('p217' in l or 'force_ic' in l or 'tcam' in l or 'Oops' in l or 'BUG:' in l or 'Call Trace' in l) and 'dmesg |' not in l and 'grep ' not in l and not l.startswith('root@'):
                note('POST_DMESG: ' + l.strip()[:950])
        note('FINAL_DEV: ' + ' ; '.join(f"{k} rxP={v['rxP']} txP={v.get('txP',0)}" for k, v in p_dev.items()))
        note('FINAL_BBH: ' + ' | '.join(p_bbh))
        note('FINAL_REASON: ' + ' '.join(f'{k}={parse_reason(p_fc).get(k,0)}' for k in ('total','r2','r12','r16','r41','r42','r56')))
    else:
        # P217-2 auto rule variants u/d/p
        r1 = do_send(f'p217{v}', rounds=1, wait_ms=20000)
        # decide success
        def success(r):
            s = r['summ']
            # pktmon must see the test UDP on Rx (or a rewritten test frame);
            # background IPv6/DNS rewrite frames are not proof of forwarding.
            return bool(s['rx'] > 0 or s['test_rewrite'] > 0)
        note('AUTO_SUCCESS=' + ('1' if success(r1) else '0'))
        # tcam readback after auto test
        tca = read_tcam('tcam-postauto')
        for l in tca.splitlines():
            if 'last:' in l or 'no active' in l:
                note('TCAM_POSTAUTO: ' + l.strip()[:1000])
        if not success(r1) and v in ('u', 'd'):
            # manual matrix on same boot
            tests = [
                ('ds_m0_v1', 'table=4 forw_mode=1 to_lan=1 egress=2 src=192.168.1.171 dst=10.0.0.2 sport=12352 dport=54332 proto=17 in_vport=1'),
                ('ds_m1_v1', 'table=4 forw_mode=1 to_lan=1 egress=2 match=1 src=192.168.1.171 dst=10.0.0.2 sport=12352 dport=54332 proto=17 in_vport=1'),
                ('ds_m2_v1', 'table=4 forw_mode=1 to_lan=1 egress=2 match=2 src=192.168.1.171 dst=10.0.0.2 sport=12352 dport=54332 proto=17 in_vport=1'),
                ('ds_m3_v1', 'table=4 forw_mode=1 to_lan=1 egress=2 match=3 src=192.168.1.171 dst=10.0.0.2 sport=12352 dport=54332 proto=17 in_vport=1'),
                ('ds_m0_v0', 'table=4 forw_mode=1 to_lan=1 egress=2 src=192.168.1.171 dst=10.0.0.2 sport=12352 dport=54332 proto=17 in_vport=0'),
                ('ds_m0_v2', 'table=4 forw_mode=1 to_lan=1 egress=2 src=192.168.1.171 dst=10.0.0.2 sport=12352 dport=54332 proto=17 in_vport=2'),
                ('ds_txflow', 'table=4 forw_mode=1 to_lan=0 tx_flow=2 egress=2 src=192.168.1.171 dst=10.0.0.2 sport=12352 dport=54332 proto=17 in_vport=1'),
                ('ds_eg1', 'table=4 forw_mode=1 to_lan=1 egress=1 src=192.168.1.171 dst=10.0.0.2 sport=12352 dport=54332 proto=17 in_vport=1'),
                ('ds_q0', 'table=4 forw_mode=1 to_lan=1 egress=2 queue=0 src=192.168.1.171 dst=10.0.0.2 sport=12352 dport=54332 proto=17 in_vport=1'),
                ('us_m0_v1', 'table=5 forw_mode=1 to_lan=1 egress=2 src=192.168.1.171 dst=10.0.0.2 sport=12352 dport=54332 proto=17 in_vport=1'),
            ]
            for tname, tokens in tests:
                sh("echo del > /sys/kernel/debug/xrdp_m3/tcam_flow", 20, f'matrix-{tname}-del')
                sh("echo 'add " + tokens + "' > /sys/kernel/debug/xrdp_m3/tcam_flow", 25, f'matrix-{tname}-add')
                tr = sh("cat /sys/kernel/debug/xrdp_m3/tcam_flow | grep -E 'last:'", 20, f'matrix-{tname}-read')
                for l in tr.splitlines():
                    if 'last:' in l:
                        note(f'MATRIX_{tname}_TCAM: ' + l.strip()[:950])
                # check add errors in dmesg
                da = sh("dmesg | grep -E 'p217 tcam_flow: (dbg|add|del|bad|unknown|rdd|drv|readback)' | tail -4", 20, f'matrix-{tname}-dmesg')
                for l in da.splitlines():
                    if 'p217 tcam_flow' in l and 'grep ' not in l and 'dmesg |' not in l and not l.startswith('root@'):
                        note(f'MATRIX_{tname}_ADDLOG: ' + l.strip()[:950])
                mt = f'p217{v}-m-{tname}'
                mr = do_send(mt, rounds=1, wait_ms=3000)
                if success(mr):
                    note('MATRIX_SUCCESS=' + tname)
                    break
            else:
                note('MATRIX_SUCCESS=none')
            sh("echo del > /sys/kernel/debug/xrdp_m3/tcam_flow", 20, 'matrix-final-del')
    # cleanup host + postcheck
    hclean = ps("Remove-NetRoute -DestinationPrefix '10.0.0.2/32' -InterfaceIndex 14 -Confirm:$false -ErrorAction SilentlyContinue; Remove-NetNeighbor -InterfaceIndex 14 -IPAddress '192.168.1.77' -Confirm:$false -ErrorAction SilentlyContinue; Get-NetAdapter -InterfaceIndex 12,14,20,27 | Format-Table ifIndex,Status,LinkSpeed,MacAddress -AutoSize; Get-NetIPAddress -InterfaceIndex 12,14,20,27 -AddressFamily IPv4 | Sort-Object InterfaceIndex | Format-Table InterfaceIndex,IPAddress,PrefixLength,AddressState -AutoSize", 60)
    open(logpath('host-cleanup.txt'), 'w').write(hclean)
    postck = sh("uname -r; cat /proc/cmdline; lsmod | grep xrdp; cat /proc/interrupts | grep -E 'xrdp_m3| 36:'; n=$(dmesg | grep -ciE 'Oops|BUG:|WARNING:|Call Trace|panic'); echo OOPSLIKE=$n; uptime", 35, 'postcheck')
    note('POSTCHECK: ' + ' | '.join(postck.strip().splitlines()[-7:])[:800])
    sh("dmesg | grep -E 'Oops|BUG:|WARNING:|Call Trace|panic' | tail -15", 25, 'dmesg-warn')
    open(logpath('summary.txt'), 'w').write('\n'.join(res) + '\n')

if __name__ == '__main__':
    main()
