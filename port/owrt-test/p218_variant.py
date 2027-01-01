#!/usr/bin/env python3
# p218 force_ic + TCAM IP_FLOW test (board already booted with TAG=p218f or TAG=p218)
# Usage: python3 p218_variant.py <f|c>
import os, re, sys, time, subprocess, threading, json

v = sys.argv[1]
assert v in ('f', 'c', 'i'), 'usage: p218_variant.py <f|c|i>'
PREFIX = 'p218f' if v in ('f', 'i') else 'p218'
LOGDIR = '/home/enthlinn/BGW320/port/owrt-test/logs'
SER = '/mnt/c/temp/serial.log'
SIN = '/mnt/c/temp/serial.in'
PS1 = r"C:\temp\m8-e3\p217-send.ps1"
POWERSHELL = '/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe'
CALLNO = 0

def logpath(name):
    if not name.startswith(PREFIX + '-'):
        name = PREFIX + '-' + name
    if not name.endswith('.txt') and not name.endswith('.json'):
        name += '.txt'
    return os.path.join(LOGDIR, name)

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
    send_chunk(b'\x03\r'); time.sleep(0.5); send_chunk(b'\r'); time.sleep(0.3)

def sh(cmd, timeout=30.0, name=None):
    global CALLNO
    CALLNO += 1
    if len(cmd) > 220:
        print('WARN long serial cmd len=%d: %s' % (len(cmd), cmd[:80]), flush=True)
    pos = os.path.getsize(SER) if os.path.exists(SER) else 0
    send_chunk(b'\r'); time.sleep(0.2)
    send_chunked(cmd + '\r')
    marker = ('ZZP218_%d_%d' % (os.getpid(), CALLNO)).encode()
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
    time.sleep(0.25)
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

def run_ps1(tag, rounds=1, wait_ms=18000, timeout=220):
    cmd = (f"& '{PS1}' -Idx 14 -SrcIp '192.168.1.171' -SrcPort 12352 -DstPort 54332 "
           f"-Rounds {rounds} -WaitMs {wait_ms} -Tag '{tag}'")
    try:
        return ps(cmd, timeout)
    except Exception as e:
        return f'PS1_ERROR: {e}'

def clean_lines(text, key):
    out = []
    for l in text.splitlines():
        if key in l and 'grep ' not in l and 'cat ' not in l and not l.startswith('root@') and not l.startswith('ZZP218'):
            out.append(l.strip())
    return out

def parse_reason(text):
    d = {}
    m = re.search(r'm2_reason total=(\d+) flow\(r2\)=(\d+) unknown_sa\(r16\)=(\d+) ip_flow_miss\(r41\)=(\d+)', text)
    if m:
        d['total'], d['r2'], d['r16'], d['r41'] = [int(x) for x in m.groups()]
    for x in re.finditer(r'm2_reason\[(\d+)\]=(\d+)', text):
        d['r' + x.group(1)] = int(x.group(2))
    for k in ('total','r2','r12','r16','r17','r41','r42','r56'):
        d.setdefault(k, 0)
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

def parse_bbh(text):
    out = []
    for m in re.finditer(r'bbh_cnt\[(\d)\]\s+(rc=\d+.*?flshpkts=\d+)', text):
        x = f'[{m.group(1)}] ' + m.group(2)
        if x not in out: out.append(x)
    return out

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
    res = {'tag': tag, 'path': wsl, 'tx': 0, 'rx': 0, 'rewrite': 0, 'test_rewrite': 0,
           'lines': 0, 'blocks': 0, 'sample_rewrites': [], 'sample_test_rewrites': []}
    if not os.path.exists(wsl):
        res['error'] = 'missing ' + wsl
        return res
    def process(h, body):
        res['blocks'] += 1
        d = re.search(r'方向 (Rx|Tx)', h)
        direction = d.group(1) if d else '?'
        isrew = bool(re.search(r'00-E0-1A-5C-24-A6\s*>\s*20-78-52-C9-7D-3C', body, re.I))
        udp = re.search(r'192\.168\.1\.171\.12352\s*>\s*10\.0\.0\.2\.54332: UDP', body)
        if isrew:
            res['rewrite'] += 1
            if len(res['sample_rewrites']) < 1:
                res['sample_rewrites'].append(f'[{direction}] ' + body[:360].replace('\n', ' | '))
        if udp:
            if direction == 'Tx': res['tx'] += 1
            elif direction == 'Rx': res['rx'] += 1
            if isrew:
                res['test_rewrite'] += 1
                if len(res['sample_test_rewrites']) < 3:
                    res['sample_test_rewrites'].append(f'[{direction}] ' + body[:500].replace('\n', ' | '))
    try:
        with open(wsl, 'r', encoding='utf-16', errors='replace') as f:
            h = None; body = []; blen = 0
            for ln in f:
                res['lines'] += 1
                if ln.startswith('['):
                    if h is not None:
                        process(h, ''.join(body))
                    h = ln; body = []; blen = 0
                elif h is not None:
                    if blen < 6000:
                        body.append(ln); blen += len(ln)
            if h is not None:
                process(h, ''.join(body))
    except Exception as e:
        res['error'] = f'read_error: {e}'
    return res

def fld(ln, key):
    m = re.search(r'(?:^|\s)' + re.escape(key) + r'=([^\s]+)', ln)
    return m.group(1) if m else None

def parse_e5scan(text):
    out = []
    for l in clean_lines(text, 'e5_dump_pb: core='):
        core = fld(l, 'core'); buf = fld(l, 'buf')
        if core is None or buf is None: continue
        res2 = fld(l, 'res2') or '0x0'
        try: res2i = int(res2, 16)
        except Exception: res2i = 0
        try: f24i = int(fld(l, 'f24') or '0', 0)
        except Exception: f24i = 0
        try: w0q = int(fld(l, 'W0q') or '0', 0)
        except Exception: w0q = 0
        try: w2tx = int(fld(l, 'W2tx') or '0', 0)
        except Exception: w2tx = 0
        score = (100 if res2i & 0x80000000 else 0) + (50 if f24i in (12, 1, 2) else 0) + \
                (40 if w0q == 161 else 0) + (10 if w2tx else 0)
        out.append({'core': int(core), 'buf': int(buf), 'score': score, 'line': l,
                    'res2': res2, 'f24': f24i, 'W0q': w0q, 'W2tx': fld(l, 'W2tx') or '0x0'})
    out.sort(key=lambda x: (-x['score'], x['core'], x['buf']))
    return out

def parse_e5detail(text):
    d = {}
    for l in clean_lines(text, 'e5_dump_pb:'):
        m = re.search(r'scratch core=(\d+) buf=(\d+) scr_hit\(PD\+0x110 bit31\)=(\d+) scr_key_nonzero=(\d+) scratch_key\[192\.\.223\]=([0-9a-fA-F ]+) scratch_res\[256\.\.277\]=([0-9a-fA-F ]+)', l)
        if m:
            d['core'] = int(m.group(1)); d['buf'] = int(m.group(2))
            d['scr_hit'] = int(m.group(3)); d['scr_key_nonzero'] = int(m.group(4))
            d['scratch_key'] = m.group(5).strip(); d['scratch_res'] = m.group(6).strip()
        m = re.search(r'detail core=(\d+) buf=(\d+) res0\.\.7=([0-9a-fA-F ]+) res2_hi8=(\d+) W0q9=(\d+) W2tx8=(\S+) W2done=(\d+)', l)
        if m:
            d['detail'] = {'core': int(m.group(1)), 'buf': int(m.group(2)),
                           'res0..7': m.group(3).strip(), 'res2_hi8': int(m.group(4)),
                           'W0q9': int(m.group(5)), 'W2tx8': m.group(6), 'W2done': int(m.group(7))}
        m = re.search(r'ctx core=(\d+) buf=(\d+) ctx\[0\.\.127\]=([0-9a-fA-F ]+)', l)
        if m:
            d['ctx'] = m.group(3).strip()
        m = re.search(r'pd core=(\d+) buf=(\d+) \[([0-9a-f]+)\.\.([0-9a-f]+)\]=([0-9a-fA-F ]+)', l)
        if m:
            d.setdefault('pd', []).append({'range': m.group(3) + '..' + m.group(4), 'hex': m.group(5).strip()})
        m = re.search(r'core=(\d+) buf=(\d+) corebase=\S+ W0=(\S+) W1=(\S+) W2=(\S+) W3=(\S+) res2=(\S+) W0q=(\d+) W2tx=(\S+) done=(\d+) f24=(\d+) f58=(\S+) f59=(\d+)', l)
        if m and 'compact' not in d:
            d['compact'] = {'core': int(m.group(1)), 'buf': int(m.group(2)),
                            'W0': m.group(3), 'W1': m.group(4), 'W2': m.group(5), 'W3': m.group(6),
                            'res2': m.group(7), 'W0q': int(m.group(8)), 'W2tx': m.group(9),
                            'done': int(m.group(10)), 'f24': int(m.group(11)),
                            'f58': m.group(12), 'f59': int(m.group(13))}
    return d

def parse_tcam_flow(text):
    d = {'raw': '', 'env': '', 'last': [], 'key': '', 'cntr': ''}
    lines = clean_lines(text, 'tcam_flow')
    for l in lines:
        if 'tcam_flow env:' in l:
            d['env'] = l; d['byte5'] = fld(l, 'byte5'); d['force_ic'] = fld(l, 'force_ic'); d['keysize'] = fld(l, 'keysize')
        if 'tcam_flow last:' in l:
            d['last'].append(l)
        if 'tcam_flow last: key=' in l:
            d['key'] = l; d['add_rc'] = fld(l, 'add_rc'); d['ctx_match'] = fld(l, 'ctx_match'); d['live_find_rc'] = fld(l, 'live_find_rc')
        if 'tcam_flow cntr:' in l:
            d['cntr'] = l
    d['raw'] = '\n'.join(lines)
    d['no_active'] = ('no active rule' in text)
    return d

def parse_tcam_cnt(text):
    d = {'raw': '', 'last_valid': None}
    lines = clean_lines(text, 'tcam_cnt')
    for l in lines:
        if 'tcam_cnt: sysconf' in l:
            d['last_valid'] = fld(l, 'last_valid'); d['byte5'] = fld(l, 'sysconf_core4_byte5'); d['force_ic'] = fld(l, 'force_ic')
        if 'tcam_cnt: tag=' in l:
            d['tagline'] = l
            m = re.search(r'cntr_id=(\d+) cntr_alloc=(\d+) add_rd_rc=(-?\d+) add_vals=([0-9,]+) del_rd_rc=(-?\d+) del_vals=([0-9,]+)', l)
            if m:
                d.update({'cntr_id': int(m.group(1)), 'cntr_alloc': int(m.group(2)),
                          'add_rd_rc': int(m.group(3)), 'add_vals': m.group(4),
                          'del_rd_rc': int(m.group(5)), 'del_vals': m.group(6)})
        if 'tcam_cnt: live_rd_rc=' in l:
            d['livel'] = l
            m = re.search(r'live_rd_rc=(-?\d+) live_vals=([0-9,]+)', l)
            if m:
                d['live_rd_rc'] = int(m.group(1)); d['live_vals'] = m.group(2)
    d['raw'] = '\n'.join(lines)
    return d

def read_reason_and_dev(tag, which):
    fc = sh("cat /sys/kernel/debug/xrdp_m3/m2_fc", 35, f'{tag}-m2fc-{which}')
    r = parse_reason(fc)
    dv_txt = sh("grep -E 'm3lan0|m3lan1|m3lan4|m3sfp0|br-lan' /proc/net/dev", 20, f'{tag}-dev-{which}')
    dv = parse_dev(dv_txt)
    return r, dv, fc

def main():
    res = []
    def note(s):
        print(s, flush=True); res.append(s)

    boot = sh("uname -r; cat /proc/cmdline; echo ===DM; dmesg | grep -E 'p218|tcam|force_ic|loaded' | tail -70", 50, 'bootcheck')
    for l in clean_lines(boot, 'p218'):
        note('BOOT: ' + l[:950])
    for l in clean_lines(boot, 'loaded'):
        if 'p218' in l or 'm3-' in l: note('BOOT: ' + l[:950])
    if '6.18' in boot: note('BOOT_KERNEL: 6.18.69 present')
    if 'root=' in boot: note('BOOT_CMDLINE: ' + [x for x in boot.splitlines() if 'root=' in x and 'cat ' not in x][:1][0][:500] if [x for x in boot.splitlines() if 'root=' in x and 'cat ' not in x] else 'root= (missing)')
    mk = sh("dmesg | grep -E 'm3-2027|p218 loaded' | head -10", 25, 'boot-marker')
    for l in clean_lines(mk, 'p218'):
        note('MARKER: ' + l[:950])
    ov = sh("grep xrdp_m3_probe /etc/modules.d/60-xrdp-m3", 20, 'overlay')
    for l in clean_lines(ov, 'xrdp_m3_probe'):
        note('OVERLAY: ' + l[:800])
    fic = sh("cat /sys/kernel/debug/xrdp_m3/force_ic", 20, 'force-ic-base')
    for l in clean_lines(fic, 'force_ic readback'):
        note('FORCE_IC_BASE: ' + l[:1200])
    tcf0 = sh("cat /sys/kernel/debug/xrdp_m3/tcam_flow", 25, 'tcam-base')
    tcfp0 = parse_tcam_flow(tcf0)
    note('TCAM_BASE_ENV: ' + (tcfp0.get('env') or '')[:500])
    note('TCAM_BASE_NOACTIVE: ' + str(tcfp0.get('no_active')))
    tcc0 = sh("cat /sys/kernel/debug/xrdp_m3/tcam_cnt", 25, 'tcam-cnt-base')
    note('TCAM_CNT_BASE: ' + ' | '.join(clean_lines(tcc0, 'tcam_cnt'))[:600])
    base_r, base_dev, base_fc = read_reason_and_dev('base', 'base')
    note('BASE_REASON: ' + ' '.join(f'{k}={base_r.get(k,0)}' for k in ('total','r2','r12','r16','r41','r42','r56')))
    for l in clean_lines(base_fc, 'm2_fc cfg'):
        note('BASECFG: ' + l[:900])
    for l in clean_lines(base_fc, 'SYS_CONF'):
        if 'core4 ' in l: note('BASECFG: ' + l[:500])
    note('BASE_DEV: ' + ' ; '.join(f"{k} rxP={x['rxP']} txP={x.get('txP',0)}" for k, x in base_dev.items()))
    base_bbh = parse_bbh(sh("cat /sys/kernel/debug/xrdp_m3/bbh_cnt", 25, 'bbh-base'))
    note('BASE_BBH: ' + ' | '.join(base_bbh))
    sh("cat /sys/kernel/debug/xrdp_m3/m2_natc | grep -E 'state:|decoded|read:'", 20, 'natc-base')
    pb0 = sh("cat /sys/kernel/debug/xrdp_m3/e5_dump_pb", 35, 'e5scan-base')
    sc0 = parse_e5scan(pb0)
    note('BASE_E5SCAN_ACTIVE: ' + str(len(sc0)) + ' | ' + ' ; '.join(f"c{x['core']}b{x['buf']}(score={x['score']},res2={x['res2']},f24={x['f24']},W0q={x['W0q']})" for x in sc0[:8])[:900])

    has_rule = [False]
    def do_test(name, rule):
        tag = f'{PREFIX}-{name}'
        out = {'name': name, 'rule': rule, 'tag': tag}
        # delete previous rule if any
        if has_rule[0]:
            sh("echo del > /sys/kernel/debug/xrdp_m3/tcam_flow", 25, f'{name}-del-prev')
            sh("dmesg | grep -E 'p218 tcam_flow: del|p217 tcam_flow: .*del' | tail -3", 20, f'{name}-del-prev-dmesg')
            has_rule[0] = False
        # add rule
        sh(f"echo 'add {rule}' > /sys/kernel/debug/xrdp_m3/tcam_flow", 25, f'{name}-add-cmd')
        sh("dmesg | grep -E 'p218 tcam_flow: (add|del)|p218 tcam_flow %s|p217 tcam_flow' | tail -8", 25, f'{name}-add-dmesg')
        tcf_txt = sh("cat /sys/kernel/debug/xrdp_m3/tcam_flow", 30, f'{name}-tcam-add')
        tf = parse_tcam_flow(tcf_txt)
        out['tcam_add'] = tf
        has_rule[0] = not tf.get('no_active')
        cnt_add = parse_tcam_cnt(sh("cat /sys/kernel/debug/xrdp_m3/tcam_cnt", 25, f'{name}-tcam-cnt-add'))
        out['tcam_cnt_add'] = cnt_add
        rp, dp, _ = read_reason_and_dev(name, 'pre')
        out['r_pre'] = rp; out['dev_pre'] = dp
        bbh_pre = parse_bbh(sh("cat /sys/kernel/debug/xrdp_m3/bbh_cnt", 25, f'{name}-bbh-pre'))
        out['bbh_pre'] = bbh_pre
        sh("cat /sys/kernel/debug/xrdp_m3/m2_natc | grep -E 'state:|decoded|read:'", 20, f'{name}-natc-pre')
        # send in background thread
        box = {}
        wait_ms = 18000
        def worker():
            try: box['out'] = run_ps1(tag, 1, wait_ms, 220)
            except Exception as e: box['out'] = f'PS1_ERROR: {e}'
        th = threading.Thread(target=worker, daemon=True); th.start()
        time.sleep(3.4)
        # immediate counters + e5 scan/detail
        cnt_imm = parse_tcam_cnt(sh("cat /sys/kernel/debug/xrdp_m3/tcam_cnt", 25, f'{name}-tcam-cnt-imm'))
        out['tcam_cnt_imm'] = cnt_imm
        r_imm, d_imm, _ = read_reason_and_dev(name, 'imm')
        out['r_imm'] = r_imm; out['dev_imm'] = d_imm
        out['bbh_imm'] = parse_bbh(sh("cat /sys/kernel/debug/xrdp_m3/bbh_cnt", 25, f'{name}-bbh-imm'))
        pb = sh("cat /sys/kernel/debug/xrdp_m3/e5_dump_pb", 35, f'{name}-e5scan-imm')
        cand = parse_e5scan(pb)
        out['e5_scan'] = cand[:8]
        dets = []
        for c in cand[:8]:
            dn = f"{name}-e5detail-c{c['core']}b{c['buf']}"
            sh(f"echo '{c['core']} {c['buf']}' > /sys/kernel/debug/xrdp_m3/e5_dump_pb", 25, f'{name}-e5sel-c{c["core"]}b{c["buf"]}')
            dt = sh("cat /sys/kernel/debug/xrdp_m3/e5_dump_pb", 35, dn)
            pd = parse_e5detail(dt)
            if pd: dets.append(pd)
        out['e5_details'] = dets
        th.join(timeout=230)
        host = box.get('out', 'PS1_TIMEOUT')
        open(logpath(f'{name}-host.txt'), 'w').write(host)
        out['host_stats'] = parse_ps_stats(host)
        note(f'{name}_HOST: ' + out['host_stats'][:900])
        summ = pktmon_summary(tag)
        out['pktmon'] = summ
        open(logpath(f'{name}-capture-summary.txt'), 'w').write(
            f"tag={tag}\nlines={summ.get('lines')} blocks={summ.get('blocks')}\n"
            f"test UDP 12352->54332: Tx={summ['tx']} Rx={summ['rx']}\n"
            f"rewritten L2 DA 00-E0-1A-5C-24-A6 SA 20-78-52-C9-7D-3C: total={summ['rewrite']} test_udp={summ['test_rewrite']}\n"
            + '\n'.join(summ.get('sample_rewrites', [])) + '\n' + '\n'.join(summ.get('sample_test_rewrites', [])) + '\n')
        note(f'{name}_PKTMON: ' + f"lines={summ.get('lines')} blocks={summ.get('blocks')} Tx={summ['tx']} Rx={summ['rx']} rewrites={summ['rewrite']} test_rewrite={summ['test_rewrite']} err={summ.get('error','')}")
        # post counters
        cnt_post = parse_tcam_cnt(sh("cat /sys/kernel/debug/xrdp_m3/tcam_cnt", 25, f'{name}-tcam-cnt-post'))
        out['tcam_cnt_post'] = cnt_post
        rp2, dp2, _ = read_reason_and_dev(name, 'post')
        out['r_post'] = rp2; out['dev_post'] = dp2
        out['bbh_post'] = parse_bbh(sh("cat /sys/kernel/debug/xrdp_m3/bbh_cnt", 25, f'{name}-bbh-post'))
        sh("cat /sys/kernel/debug/xrdp_m3/m2_natc | grep -E 'state:|decoded|read:'", 20, f'{name}-natc-post')
        tcf_post = sh("cat /sys/kernel/debug/xrdp_m3/tcam_flow", 25, f'{name}-tcam-post')
        out['tcam_post'] = parse_tcam_flow(tcf_post)
        # del rule and snapshot
        if has_rule[0]:
            sh("echo del > /sys/kernel/debug/xrdp_m3/tcam_flow", 25, f'{name}-del')
            del_dm = sh("dmesg | grep -E 'p218 tcam_flow: del|p217 tcam_flow: .*del' | tail -3", 20, f'{name}-del-dmesg')
            out['del_dmesg'] = clean_lines(del_dm, 'tcam_flow')
            has_rule[0] = False
        cnt_after = parse_tcam_cnt(sh("cat /sys/kernel/debug/xrdp_m3/tcam_cnt", 25, f'{name}-tcam-cnt-afterdel'))
        out['tcam_cnt_afterdel'] = cnt_after
        # notes
        note(f'{name}_TCAM_ENV: ' + (tf.get('env') or '')[:420])
        for l in tf.get('last', []): note(f'{name}_TCAM_LAST: ' + l[:900])
        note(f'{name}_TCAM_CNT_ADD: ' + ' | '.join(clean_lines(json.dumps(cnt_add), 'tcam_cnt'))[:100] if False else f"{name}_TCAM_CNT_ADD: cntr_id={cnt_add.get('cntr_id')} alloc={cnt_add.get('cntr_alloc')} add_vals={cnt_add.get('add_vals')} live={cnt_add.get('live_vals')}")
        note(f'{name}_IMM_REASON: ' + ' '.join(f'{k}={r_imm.get(k,0)}' for k in ('total','r2','r12','r16','r41','r42','r56')))
        note(f'{name}_POST_REASON: ' + ' '.join(f'{k}={rp2.get(k,0)}' for k in ('total','r2','r12','r16','r41','r42','r56')))
        note(f'{name}_POST_DELTA: ' + f"total+{rp2.get('total',0)-rp.get('total',0)} r2+{rp2.get('r2',0)-rp.get('r2',0)} r16+{rp2.get('r16',0)-rp.get('r16',0)} r41+{rp2.get('r41',0)-rp.get('r41',0)} r56+{rp2.get('r56',0)-rp.get('r56',0)}")
        note(f'{name}_POST_DEV: ' + dev_delta(dp, dp2))
        note(f'{name}_POST_BBH: ' + ' | '.join(out['bbh_post']))
        note(f'{name}_TCAM_CNT_POST: ' + f"live_vals={cnt_post.get('live_vals')} del_vals={cnt_post.get('del_vals')} last_valid={cnt_post.get('last_valid')}")
        note(f'{name}_DEL_DMESG: ' + ' | '.join(out.get('del_dmesg', []))[:700])
        # e5 summaries
        for d in dets:
            note(f"{name}_E5 c{d.get('core')}b{d.get('buf')}: scr_hit={d.get('scr_hit')} scr_key_nonzero={d.get('scr_key_nonzero')} key={d.get('scratch_key','')[:96]} res={d.get('scratch_res','')} res0..7={(d.get('detail') or {}).get('res0..7','')[:128]}")
        if not dets: note(f'{name}_E5: no active details captured')
        out['pick'] = {'fx': bool(summ['rx'] > 0 or summ['test_rewrite'] > 0),
                       'trap': bool((rp2.get('r2',0) - rp.get('r2',0)) > 0 or (rp2.get('r56',0) - rp.get('r56',0)) > 0),
                       'cnt': bool(cnt_post.get('live_vals') not in (None, '0,0,0,0,0,0'))}
        return out

    all_out = {'variant': v, 'prefix': PREFIX, 'tests': []}
    if v == 'f':
        # DS table4 in=0 first; then in=1 if no effect; then US table5 in=1; then wild match=4
        to_run = [('ds4_in0_fwd', 'table=4 match=0 in=0 action=forward'),
                  ('ds4_in0_host', 'table=4 match=0 in=0 action=host trap=flow')]
        first = []
        for nm, rule in to_run:
            r = do_test(nm, rule); all_out['tests'].append(r); first.append(r)
        effect0 = any(t['pick']['fx'] or t['pick']['trap'] or t['pick']['cnt'] for t in first)
        if not effect0:
            for nm, rule in [('ds4_in1_fwd', 'table=4 match=0 in=1 action=forward'),
                             ('ds4_in1_host', 'table=4 match=0 in=1 action=host trap=flow')]:
                all_out['tests'].append(do_test(nm, rule))
        for nm, rule in [('us5_in1_fwd', 'table=5 match=0 in=1 action=forward'),
                         ('us5_in1_host', 'table=5 match=0 in=1 action=host trap=flow'),
                         ('wild4_in0_fwd', 'table=4 match=4 in=0 action=forward'),
                         ('wild4_in0_host', 'table=4 match=4 in=0 action=host trap=flow')]:
            all_out['tests'].append(do_test(nm, rule))
    elif v == 'i':
        # Lead follow-up: table4 DS in=2 host then forward; if no hit, in=3 and in=4.
        pairs = [('ds4_in2_host', 'table=4 match=0 in=2 action=host trap=flow'),
                 ('ds4_in2_fwd', 'table=4 match=0 in=2 action=forward')]
        first = [do_test(nm, rule) for nm, rule in pairs]
        all_out['tests'].extend(first)
        def hit_of(t):
            d = t.get('e5_details') or []
            sch = any(int(x.get('scr_hit') or 0) != 0 for x in d)
            cpost = t.get('tcam_cnt_post') or {}
            lv = str(cpost.get('live_vals') or '0,0,0,0,0,0')
            cadd = t.get('tcam_cnt_add') or {}
            av = str(cadd.get('add_vals') or '0,0,0,0,0,0')
            return bool(t['pick']['fx'] or t['pick']['trap'] or sch or lv != '0,0,0,0,0,0' or av != '0,0,0,0,0,0')
        if not any(hit_of(t) for t in first):
            for iv in (3, 4):
                all_out['tests'].append(do_test(f'ds4_in{iv}_host', f'table=4 match=0 in={iv} action=host trap=flow'))
                all_out['tests'].append(do_test(f'ds4_in{iv}_fwd', f'table=4 match=0 in={iv} action=forward'))
                if any(hit_of(t) for t in all_out['tests']):
                    break
    else:
        all_out['tests'].append(do_test('ds4_in0_fwd', 'table=4 match=0 in=0 action=forward'))

    if has_rule[0]:
        sh("echo del > /sys/kernel/debug/xrdp_m3/tcam_flow", 25, 'final-del')
    # host cleanup
    hclean = ps("Remove-NetRoute -DestinationPrefix '10.0.0.2/32' -InterfaceIndex 14 -Confirm:$false -ErrorAction SilentlyContinue; Remove-NetNeighbor -InterfaceIndex 14 -IPAddress '192.168.1.77' -Confirm:$false -ErrorAction SilentlyContinue; Get-NetAdapter -InterfaceIndex 12,14,20,27 | Format-Table ifIndex,Status,LinkSpeed,MacAddress -AutoSize; Get-NetIPAddress -InterfaceIndex 12,14,20,27 -AddressFamily IPv4 | Sort-Object InterfaceIndex | Format-Table InterfaceIndex,IPAddress,PrefixLength,AddressState -AutoSize", 60)
    open(logpath('host-cleanup.txt'), 'w').write(hclean)
    postck = sh("uname -r; cat /proc/cmdline; lsmod | grep xrdp; cat /proc/interrupts | grep -E 'xrdp_m3| 36:'; n=$(dmesg | grep -ciE 'Oops|BUG:|WARNING:|Call Trace|panic'); echo OOPSLIKE=$n; uptime", 35, 'postcheck')
    note('POSTCHECK: ' + ' | '.join(postck.strip().splitlines()[-7:])[:800])
    sh("dmesg | grep -E 'Oops|BUG:|WARNING:|Call Trace|panic' | tail -15", 25, 'dmesg-warn')
    open(logpath('summary.txt'), 'w').write('\n'.join(res) + '\n')
    open(logpath('results.json'), 'w').write(json.dumps(all_out, indent=1, ensure_ascii=False))

if __name__ == '__main__':
    main()
