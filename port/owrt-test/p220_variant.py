#!/usr/bin/env python3
# p220: TCAM action/host/fwd/drop matrix + BE e5_dump_pb + tcam cfg readback
# Board must already be booted with TAG=p220. Uses serial console echo-off to
# avoid marker characters interleaving long debugfs reads.
import os, re, sys, time, json, importlib.util

BASE_PATH = '/home/enthlinn/BGW320/port/owrt-test/p218_variant.py'
spec = importlib.util.spec_from_file_location('p218v', BASE_PATH)
base = importlib.util.module_from_spec(spec)
sys.argv = ['p220', 'f']
spec.loader.exec_module(base)
sys.argv = ['p220']

PREFIX = 'p220'
LOGDIR = '/home/enthlinn/BGW320/port/owrt-test/logs'
SER = '/mnt/c/temp/serial.log'
SIN = '/mnt/c/temp/serial.in'
PS1 = r"C:\temp\m8-e3\p217-send.ps1"
POWERSHELL = '/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe'
DBG = '/sys/kernel/debug/xrdp_m3'
E5PB = DBG + '/e5_dump_pb'
TCF = DBG + '/tcam_flow'
TCNT = DBG + '/tcam_cnt'
DMEM = DBG + '/rnr_dmem'
M2FC = DBG + '/m2_fc'
BBH = DBG + '/bbh_cnt'
NATC = DBG + '/m2_natc'
CALLNO = 0
os.makedirs(LOGDIR, exist_ok=True)


def logpath(name):
    if not name.startswith('p220-'):
        name = 'p220-' + name
    if not name.endswith(('.txt', '.json')):
        name += '.txt'
    return os.path.join(LOGDIR, name)


def save(name, text):
    with open(logpath(name), 'w') as f:
        f.write(text)


def send_chunk(b):
    tmp = SIN + '.tmp'
    with open(tmp, 'wb') as f:
        f.write(b)
    os.replace(tmp, SIN)
    t = time.time()
    while os.path.exists(SIN) and time.time() - t < 1.0:
        time.sleep(0.02)
    time.sleep(0.04)


def send_chunked(s):
    b = s.encode()
    for i in range(0, len(b), 40):
        send_chunk(b[i:i + 40])


def clear_prompt():
    send_chunk(b'\x03\r')
    time.sleep(0.6)
    send_chunk(b'\r')
    time.sleep(0.3)


PROMPT_RE = re.compile(rb'root@ImmortalWrt:~\s*#\s*$')


def init_echo_off():
    # stty is absent on this rootfs; instead sh() waits for the shell prompt
    # after each command and only then sends the marker, so echoed marker
    # input cannot interleave with long debugfs output.
    send_chunk(b'\r'); time.sleep(0.5)
    send_chunk(b'\r'); time.sleep(0.3)


def sh(cmd, timeout=60.0, name=None):
    global CALLNO
    CALLNO += 1
    if len(cmd) > 220:
        print('WARN long serial cmd len=%d: %s' % (len(cmd), cmd[:70]), flush=True)
    # absorb any stale prompt first, then record the stream position
    send_chunk(b'\r'); time.sleep(0.12)
    pos = os.path.getsize(SER) if os.path.exists(SER) else 0
    send_chunked(cmd + '\r')
    t0 = time.time(); buf = b''; prompt_seen = False
    while time.time() - t0 < timeout:
        time.sleep(0.10)
        try:
            with open(SER, 'rb') as f:
                f.seek(pos); buf = f.read()
        except FileNotFoundError:
            pass
        if buf and PROMPT_RE.search(buf[-300:]):
            prompt_seen = True
            break
    if not prompt_seen:
        print('WARN prompt timeout %.0fs cmd=%s' % (timeout, cmd[:70]), flush=True)
        clear_prompt()
    marker = ('ZZP220_%d_%d' % (os.getpid(), CALLNO)).encode()
    time.sleep(0.12)
    mpos = os.path.getsize(SER) if os.path.exists(SER) else 0
    send_chunked('echo ' + marker.decode() + '\r')
    t1 = time.time(); mbuf = b''
    while time.time() - t1 < 20.0:
        time.sleep(0.08)
        try:
            with open(SER, 'rb') as f:
                f.seek(mpos); mbuf = f.read()
        except FileNotFoundError:
            pass
        if re.search(rb'(?m)^' + marker + rb'\r?$', mbuf):
            break
    time.sleep(0.10)
    try:
        with open(SER, 'rb') as f:
            f.seek(pos); full = f.read()
    except FileNotFoundError:
        full = buf + mbuf
    text = full.decode('utf-8', 'replace')
    if name:
        save(name, '# CMD: ' + cmd + '\n' + text)
    return text


def clean(text):
    out = []
    for l in text.splitlines():
        if l.startswith('# CMD:'):
            continue
        if l.startswith('root@') or l.startswith('ZZP220') or l.strip() == '':
            continue
        out.append(l.strip())
    return out


def fld(ln, key):
    m = re.search(r'(?:^|\s)' + re.escape(key) + r'=([^\s]+)', ln)
    return m.group(1) if m else None


# ---------------- parsers ----------------

def parse_m2fc(text):
    d = {'cfg': '', 'sysconf': {}, 'dctx': {}, 'reason': {}, 'total': 0, 'raw_lines': []}
    for l in clean(text):
        if 'm2_fc cfg:' in l:
            d['cfg'] = l; d['cfg_fields'] = {k: v for k, v in re.findall(r'(\w+)=([^\s]+)', l)}
        if 'm2_fc core4 SYS_CONF' in l:
            d['sysconf']['core4'] = l
        for x in re.finditer(r'm2_fc core(\d+) SYS_CONF@[^:]+: (.*)', l):
            if int(x.group(1)) in (4, 5, 6):
                d['sysconf']['core' + x.group(1)] = x.group(2)
        m = re.search(r'm2_fc dctx\[(\d+)\]: raw16=([0-9a-f]+) byte1_bit0=(\d+)', l)
        if m:
            d['dctx'][m.group(1)] = {'raw16': m.group(2), 'byte1_bit0': int(m.group(3))}
        m = re.search(r'm2_reason full=1 total=(\d+) flow\(r2\)=(\d+) unknown_sa\(r16\)=(\d+) ip_flow_miss\(r41\)=(\d+)', l)
        if m:
            d['total'], d['r2'], d['r16'], d['r41'] = [int(x) for x in m.groups()]
        m = re.search(r'm2_reason\[(\d+)\]=(\d+)', l)
        if m:
            d['reason'][m.group(1)] = int(m.group(2))
        d['raw_lines'].append(l)
    for i in range(64):
        d['reason'].setdefault(str(i), 0)
    d.setdefault('total', 0); d.setdefault('r2', 0); d.setdefault('r16', 0); d.setdefault('r41', 0)
    return d


def parse_dmem(text):
    dm = {}
    for l in clean(text):
        m = re.search(r'dmem core=(\d+) addr=0x([0-9a-fA-F]+) len=(\d+):(.*)$', l)
        if not m:
            continue
        core = int(m.group(1)); addr = int(m.group(2), 16); ln = int(m.group(3))
        toks = re.findall(r'\b[0-9a-fA-F]{2}\b', m.group(4))
        try:
            bs = bytes(int(x, 16) for x in toks)
        except Exception:
            bs = b''
        dm.setdefault(core, {})[addr] = {'len': ln, 'bytes': bs, 'hex': m.group(4).strip()}
    return dm


def cfg16(dm, core, addr):
    e = dm.get(core, {}).get(addr)
    if not e or len(e['bytes']) < 16:
        return None
    b = e['bytes']
    return {
        'raw': b[:16].hex(' '),
        'res': int.from_bytes(b[0:2], 'big'),
        'ctx': int.from_bytes(b[2:4], 'big'),
        'cmd': int.from_bytes(b[4:6], 'big'),
        'scratch': int.from_bytes(b[6:8], 'big'),
        'ks': int.from_bytes(b[8:10], 'big'),
        'cls': int.from_bytes(b[12:16], 'big'),
    }


def dmem_summary(dm):
    out = {'cores': sorted(dm.keys()), 'cfg': {}, 'slots': {}}
    for core in (4, 5, 6):
        cfg = {}
        base = dm.get(core, {}).get(0x1aa0)
        if base and len(base['bytes']) >= 96:
            for idx in range(6):
                b = base['bytes'][idx * 16:(idx + 1) * 16]
                key = f'idx{idx}'
                cfg[key] = {
                    'raw': b.hex(' '),
                    'res': int.from_bytes(b[0:2], 'big'),
                    'ctx': int.from_bytes(b[2:4], 'big'),
                    'cmd': int.from_bytes(b[4:6], 'big'),
                    'scratch': int.from_bytes(b[6:8], 'big'),
                    'ks': int.from_bytes(b[8:10], 'big'),
                    'cls': int.from_bytes(b[12:16], 'big'),
                }
            cfg['cfg4'] = cfg['idx4']; cfg['cfg5'] = cfg['idx5']
        out['cfg'][str(core)] = cfg
        slotmap = {}
        rng = dm.get(core, {}).get(0x1e00)
        if rng and len(rng['bytes']) >= 0x200:
            for k in range(8):
                off = k * 0x40
                b = rng['bytes'][off:off + 0x40]
                words = [b[i:i + 4].hex() for i in range(0, 0x40, 4)]
                slotmap[f'0x{0x1e00 + off:04x}'] = words
        out['slots'][str(core)] = slotmap
    return out


def decode_cmd_word(hexword):
    """p219/p220 verified BE word layout:
    src_offset:8 | size:4 | cmdid:4 | zero:1 | reserved1:7 | term:1 | reserved2:1 | dst_offset:6
    (bit fields from MSB to LSB as printed by tcam tool). We return raw components."""
    try:
        w = int(hexword, 16)
    except Exception:
        return None
    return {
        'word': hexword,
        'src_offset': (w >> 24) & 0xff,
        'size': (w >> 20) & 0xf,
        'cmdid': (w >> 16) & 0xf,
        'dst_offset': w & 0x3f,
        'term': (w >> 7) & 1,
    }


def parse_e5all(text):
    bufs = {}
    active = 2
    for l in clean(text):
        if 'e5_dump_pb: active=' in l:
            m = re.search(r'active=(\d+)', l)
            if m:
                active = int(m.group(1))
        m = re.search(r'e5_dump_pb: core=(\d+) buf=(\d+) corebase=(\S+) W0=(\S+) W1=(\S+) W2=(\S+) W3=(\S+) res2_be=(\S+) W0q=(\d+) W2tx=(\S+) done=(\d+) f24=(\d+) f58=(\S+) f59=(\d+) txidx=(\S+)', l)
        if m:
            k = (int(m.group(1)), int(m.group(2)))
            bufs.setdefault(k, {})['compact'] = {
                'corebase': m.group(3), 'W0': m.group(4), 'W1': m.group(5), 'W2': m.group(6), 'W3': m.group(7),
                'res2_be': m.group(8), 'W0q': int(m.group(9)), 'W2tx': m.group(10), 'done': int(m.group(11)),
                'f24': int(m.group(12)), 'f58': m.group(13), 'f59': int(m.group(14)), 'txidx': m.group(15),
            }
            continue
        m = re.search(r'scan core=(\d+) buf=(\d+) res0\.\.7_be=([0-9a-f ]+?) scratch_key\[192\.\.223\]=([0-9a-f]+) scratch_res\[256\.\.277\]=([0-9a-f]+) ctx\[384\.\.511\]=([0-9a-f]+)', l)
        if m:
            k = (int(m.group(1)), int(m.group(2)))
            bufs.setdefault(k, {})['scan'] = {
                'res0..7_be': m.group(3).split(), 'scratch_key': m.group(4),
                'scratch_res': m.group(5), 'ctx384': m.group(6),
            }
            continue
        m = re.search(r'scratch core=(\d+) buf=(\d+) scr_hit\(PD\+0x110 bit31\)=(\d+) scr_key_nonzero=(\d+) scratch_key\[192\.\.223\]=([0-9a-f]+) scratch_res\[256\.\.277\]=([0-9a-f]+)', l)
        if m:
            k = (int(m.group(1)), int(m.group(2)))
            bufs.setdefault(k, {})['scratch'] = {
                'scr_hit': int(m.group(3)), 'scr_key_nonzero': int(m.group(4)),
                'scratch_key': m.group(5), 'scratch_res': m.group(6),
            }
            continue
        m = re.search(r'detail core=(\d+) buf=(\d+) res0\.\.7_be=([0-9a-f ]+?) res2_bits15_8=(\d+) res7_b31=(\d+) W0q9=(\d+) W2tx8=(\S+) W2done=(\d+)', l)
        if m:
            k = (int(m.group(1)), int(m.group(2)))
            bufs.setdefault(k, {})['detail'] = {
                'res0..7_be': m.group(3).split(), 'res2_bits15_8': int(m.group(4)),
                'res7_b31': int(m.group(5)), 'W0q9': int(m.group(6)),
                'W2tx8': m.group(7), 'W2done': int(m.group(8)),
            }
            continue
        m = re.search(r'ctx core=(\d+) buf=(\d+) ctx\[0\.\.127\]=([0-9a-f]+)', l)
        if m:
            k = (int(m.group(1)), int(m.group(2)))
            bufs.setdefault(k, {})['ctx128'] = m.group(3)
            continue
        m = re.search(r'pd core=(\d+) buf=(\d+) \[([0-9a-f]+)\.\.([0-9a-f]+)\]=([0-9a-f]+)', l)
        if m:
            k = (int(m.group(1)), int(m.group(2)))
            bufs.setdefault(k, {}).setdefault('pd', []).append({
                'range': m.group(3) + '..' + m.group(4), 'hex': m.group(5),
            })
    return {'active_reported': active, 'buffers': {f'c{k[0]}b{k[1]}': v for k, v in sorted(bufs.items())}}


def is_test_buf(entry):
    key = ''
    if 'scan' in entry:
        key += entry['scan'].get('scratch_key', '')
    if 'scratch' in entry:
        key += entry['scratch'].get('scratch_key', '')
    k = key.lower()
    return ('c0a801ab' in k or ('3040' in k and 'd43c' in k) or
            ('0a000002' in k and set('c0a801ab') <= set(k)))


def e5_summary(e5):
    rows = []
    test_matches = []
    for name, e in e5['buffers'].items():
        scan = e.get('scan', {})
        det = e.get('detail', {})
        scr = e.get('scratch', {})
        comp = e.get('compact', {})
        row = {
            'buf': name,
            'res2_be': comp.get('res2_be'),
            'res7_b31': det.get('res7_b31'),
            'scr_hit': scr.get('scr_hit'),
            'scr_key_nonzero': scr.get('scr_key_nonzero'),
            'W0q': comp.get('W0q'), 'W2tx': comp.get('W2tx'), 'done': comp.get('done'),
            'f24': comp.get('f24'), 'res2_bits15_8': det.get('res2_bits15_8'),
            'key_hex': (scan.get('scratch_key') or scr.get('scratch_key') or '')[:80],
            'res_hex': ' '.join(det.get('res0..7_be') or scan.get('res0..7_be') or []),
            'is_test': is_test_buf(e),
        }
        rows.append(row)
        if row['is_test']:
            test_matches.append({'buf': name, 'entry': e, 'row': row})
    return {'active_reported': e5['active_reported'], 'rows': rows, 'test_matches': test_matches}


def parse_tcam_cnt_raw(text):
    d = {'raw': []}
    for l in clean(text):
        if 'tcam_cnt' in l:
            d['raw'].append(l)
            m = re.search(r'live_vals=([0-9,]+)', l)
            if m:
                d['live_vals'] = m.group(1)
            m = re.search(r'add_vals=([0-9,]+)', l)
            if m:
                d['add_vals'] = m.group(1)
            m = re.search(r'last_valid=(\d+)', l)
            if m:
                d['last_valid'] = m.group(1)
    return d


def parse_pktmon(tag):
    wsl = '/mnt/c/temp/m8-e3/' + tag + '.txt'
    res = {'tag': tag, 'path': wsl, 'exists': os.path.exists(wsl), 'lines': 0, 'blocks': 0,
           'udp_Tx': 0, 'udp_Rx': 0, 'rewrite_to_if20': 0, 'rewrite_to_if14': 0,
           'test_rewrite': 0, 'sample_rewrite': [], 'sample_udp': []}
    if not res['exists']:
        return res
    try:
        with open(wsl, 'r', encoding='utf-16', errors='replace') as f:
            h = None; body = []; blen = 0
            def process(header, b):
                res['blocks'] += 1
                dm = re.search(r'方向 (Rx|Tx)', header)
                direction = dm.group(1) if dm else '?'
                udp = re.search(r'192\.168\.1\.171\.12352\s*>\s*10\.0\.0\.2\.54332: UDP', b)
                if udp:
                    res['udp_' + direction] += 1
                    if len(res['sample_udp']) < 2:
                        res['sample_udp'].append('[' + direction + '] ' + b[:400].replace('\n', ' | '))
                if re.search(r'20-78-52-C9-7D-3C\s*>\s*00-E0-1A-5C-24-A6', b, re.I):
                    res['rewrite_to_if20'] += 1
                    if udp:
                        res['test_rewrite'] += 1
                    if len(res['sample_rewrite']) < 2:
                        res['sample_rewrite'].append('[' + direction + '] ' + b[:500].replace('\n', ' | '))
                if re.search(r'00-E0-1A-5C-24-A6\s*>\s*20-78-52-C9-7D-3C', b, re.I):
                    res['rewrite_to_if14'] += 1
                    if udp:
                        res['test_rewrite'] += 1
                    if len(res['sample_rewrite']) < 2:
                        res['sample_rewrite'].append('[' + direction + '] ' + b[:500].replace('\n', ' | '))
            for ln in f:
                res['lines'] += 1
                if ln.startswith('['):
                    if h is not None:
                        process(h, ''.join(body))
                    h = ln; body = []; blen = 0
                elif h is not None:
                    if blen < 8000:
                        body.append(ln); blen += len(ln)
            if h is not None:
                process(h, ''.join(body))
    except Exception as e:
        res['error'] = repr(e)
    return res


# ---------------- capture helpers ----------------

def get_m2fc(name):
    txt = sh(f"dd if={M2FC} bs=32768 count=1 2>/dev/null > /tmp/p220-m2fc.txt; cat /tmp/p220-m2fc.txt", 50, name)
    return parse_m2fc(txt), txt


def get_dmem(name):
    txt = sh(f"dd if={DMEM} bs=32768 count=1 2>/dev/null > /tmp/p220-dmem.txt; cat /tmp/p220-dmem.txt", 60, name)
    dm = parse_dmem(txt)
    return dmem_summary(dm), txt


def get_e5all(name):
    sh(f"echo all > {E5PB}", 20, name + '-cmd')
    txt = sh(f"dd if={E5PB} bs=131072 count=1 2>/dev/null > /tmp/p220-e5all.txt; cat /tmp/p220-e5all.txt", 90, name)
    e5 = parse_e5all(txt)
    sh(f"echo scan > {E5PB}", 15, name + '-scanreset')
    return e5_summary(e5), txt


def get_dev(name):
    txt = sh("grep -E 'm3lan0|m3lan1|m3lan4|m3sfp0|br-lan' /proc/net/dev", 25, name)
    return base.parse_dev(txt), txt


def get_bbh(name):
    txt = sh(f"cat {BBH}", 25, name)
    return base.parse_bbh(txt), txt


def get_tcf(name):
    txt = sh(f"cat {TCF}", 30, name)
    return base.parse_tcam_flow(txt), txt


def get_tcnt(name):
    txt = sh(f"cat {TCNT}", 25, name)
    return parse_tcam_cnt_raw(txt), txt


def get_dmesg(name):
    txt = sh(f"dmesg -c > /tmp/p220-dmesg-raw.txt; grep -E 'p220|p218|tcam|force_ic|e5_dump_pb: (core|active)|Oops|BUG' /tmp/p220-dmesg-raw.txt | tail -100", 35, name)
    return txt


def get_natc(name):
    txt = sh(f"grep -E 'state:|decoded|read:|added=' {NATC} | tail -30", 25, name)
    return txt


def reason_delta(pre, post):
    d = {}
    for i in range(64):
        k = str(i)
        dv = post['reason'].get(k, 0) - pre['reason'].get(k, 0)
        if dv != 0:
            d[k] = dv
    return d


def dev_delta(a, b):
    out = {}
    for k in ('m3lan0', 'm3lan1', 'm3lan4', 'm3sfp0', 'br-lan'):
        if k in a and k in b:
            out[k] = {
                'rxB': b[k]['rxB'] - a[k]['rxB'], 'rxP': b[k]['rxP'] - a[k]['rxP'],
                'txB': b[k].get('txB', 0) - a[k].get('txB', 0), 'txP': b[k].get('txP', 0) - a[k].get('txP', 0),
            }
    return out


def main():
    init_echo_off()
    results = {'prefix': PREFIX, 'tests': [], 'baseline': {}}
    note = lambda s: print(s, flush=True)

    # ---------------- P220-0 baseline ----------------
    boot = sh("uname -r; cat /proc/cmdline; echo ===DM; dmesg | grep -E 'p220|p218|tcam|force_ic|loaded' | tail -80", 45, 'bootcheck')
    for l in clean(boot):
        note('BOOT: ' + l[:900])
    ov = sh("grep xrdp_m3_probe /etc/modules.d/60-xrdp-m3", 20, 'overlay')
    for l in clean(ov):
        note('OVERLAY: ' + l[:1000])
    mk = sh("dmesg | grep -E 'm3-2027-01-01-p220|p220 loaded|p220_tcam|p218 tcam' | tail -20", 25, 'marker')
    for l in clean(mk):
        note('MARKER: ' + l[:900])
    tcf0, _ = get_tcf('base-tcam')
    note('TCAM_BASE_ENV: ' + (tcf0.get('env') or '')[:500])
    note('TCAM_BASE_NOACTIVE: ' + str(tcf0.get('no_active')))
    tcnt0, _ = get_tcnt('base-tcamcnt')
    note('TCAM_CNT_BASE: ' + ' | '.join(tcnt0['raw'])[:800])
    dm0, _ = get_dmem('base-dmem')
    note('DMEM_BASE_FIXED_RANGES: cores=' + str(dm0['cores']) + ' core4_cfg4=' + str(dm0['cfg'].get('4', {}).get('cfg4')) +
         ' core4_cfg5=' + str(dm0['cfg'].get('4', {}).get('cfg5')))
    for addr in ('0x1e00', '0x1e40', '0x1e80', '0x1ec0', '0x1f00', '0x1f40', '0x1f80', '0x1fc0'):
        w = dm0['slots'].get('4', {}).get(addr, [])[:4]
        note('DMEM_BASE_SLOT %s: %s' % (addr, ' '.join(w)))
    e50, _ = get_e5all('base-e5all')
    note('BASE_E5_ACTIVE: %d rows=%s' % (e50['active_reported'], json.dumps(e50['rows'])[:1200]))
    bbh0, _ = get_bbh('base-bbh')
    note('BASE_BBH: ' + ' | '.join(bbh0)[:500])
    dev0, _ = get_dev('base-dev')
    note('BASE_DEV: ' + ' ; '.join(f"{k} rxP={x['rxP']} txP={x.get('txP',0)}" for k, x in dev0.items()))
    r0, _ = get_m2fc('base-m2fc')
    note('BASE_REASON: total=%d r2=%d r16=%d r41=%d r56=%d r12=%d r42=%d' %
         (r0['total'], r0['r2'], r0['r16'], r0['r41'], r0['reason'].get('56', 0), r0['reason'].get('12', 0), r0['reason'].get('42', 0)))
    note('BASE_CFG: ' + r0['cfg'][:700])
    note('BASE_SYSCONF: ' + str(r0['sysconf'].get('core4', ''))[:400])
    note('BASE_NATC: ' + get_natc('base-natc')[:400])
    results['baseline'] = {
        'boot': clean(boot), 'overlay': clean(ov), 'marker': clean(mk),
        'env': tcf0.get('env'), 'tcam_cnt': tcnt0, 'dmem': dm0, 'e5': e50,
        'bbh': bbh0, 'dev': dev0, 'reason': {k: r0['reason'][k] for k in map(str, range(64))},
        'total': r0['total'], 'cfg': r0['cfg'], 'sysconf': r0['sysconf'],
    }
    get_dmesg('base-dmesg')

    # ---------------- tests ----------------
    tests = [
        ('P220-1', 'add table=5 match=0 in=1 action=host trap=flow'),
        ('P220-2', 'add table=5 match=0 in=1 action=fwd to_lan=1 egress=2 tx_flow=2 queue=161 forw_mode=flow'),
        ('P220-3', 'add table=5 match=0 in=1 action=fwd to_lan=1 egress=2 tx_flow=2 queue=161 forw_mode=pkt'),
        ('P220-4', 'add table=5 match=0 in=1 action=drop'),
        ('P220-5', 'add table=4 match=0 in=1 action=host trap=flow'),
    ]
    for tname, addcmd in tests:
        tag = f'p220-{tname}'
        out = {'name': tname, 'add_cmd': addcmd, 'tag': tag}
        note('===== %s : %s =====' % (tname, addcmd))
        # ensure no old rule
        sh(f"echo del > {TCF}", 20, f'{tname}-del-pre')
        # add
        sh(f"echo '{addcmd}' > {TCF}", 25, f'{tname}-add-cmd')
        tf_add, _ = get_tcf(f'{tname}-tcam-add')
        out['tcam_add'] = tf_add
        note('TCAM_ADD: env=%s' % (tf_add.get('env') or '')[:300])
        for l in tf_add.get('last', [])[:3]:
            note('TCAM_ADD_LAST: ' + l[:700])
        note('TCAM_ADD_RAW: ' + (tf_add.get('raw') or '')[:900])
        tcnt_add, _ = get_tcnt(f'{tname}-tcamcnt-add')
        out['tcam_cnt_add'] = tcnt_add
        note('TCAM_CNT_ADD: ' + ' | '.join(tcnt_add['raw'])[:500])
        dm_add, _ = get_dmem(f'{tname}-dmem-add')
        out['dmem_add'] = dm_add
        c4 = dm_add['cfg'].get('4', {})
        note('DMEM_ADD_CORECFG: cfg4=%s cfg5=%s' % (c4.get('cfg4'), c4.get('cfg5')))
        for addr in ('0x1e80', '0x1ec0', '0x1f00', '0x1f40', '0x1f80'):
            ws = dm_add['slots'].get('4', {}).get(addr, [])[:8]
            dec = [decode_cmd_word(w) for w in ws[:8] if w != '00000000'][:8]
            note('DMEM_ADD_SLOT %s: %s | dec=%s' % (addr, ' '.join(ws), json.dumps(dec)[:400]))
        # pre counters
        rpre, _ = get_m2fc(f'{tname}-m2fc-pre')
        dpre, _ = get_dev(f'{tname}-dev-pre')
        bpre, _ = get_bbh(f'{tname}-bbh-pre')
        # PS1 send + pktmon 18s
        ps_out = base.ps(f"& '{PS1}' -Idx 14 -SrcIp '192.168.1.171' -SrcPort 12352 -DstPort 54332 -Rounds 1 -WaitMs 18000 -Tag '{tag}'", 220)
        save(f'{tname}-ps1', ps_out)
        note('PS1: ' + ' | '.join([l.strip() for l in ps_out.splitlines() if 'sent_' in l or 'done ' in l or 'pre if' in l or 'post if' in l])[-700:])
        time.sleep(2.0)
        # post counters
        rpost, _ = get_m2fc(f'{tname}-m2fc-post')
        dpost, _ = get_dev(f'{tname}-dev-post')
        bpost, _ = get_bbh(f'{tname}-bbh-post')
        tcnt_post, _ = get_tcnt(f'{tname}-tcamcnt-post')
        e5, e5raw = get_e5all(f'{tname}-e5all')
        natc = get_natc(f'{tname}-natc-post')
        dmgs = get_dmesg(f'{tname}-dmesg')
        del_txt = sh(f"echo del > {TCF}", 25, f'{tname}-del-cmd')
        tf_del, _ = get_tcf(f'{tname}-tcam-del')
        tcnt_del, _ = get_tcnt(f'{tname}-tcamcnt-del')
        dm_del, _ = get_dmem(f'{tname}-dmem-del')
        out.update({
            'reason_pre': {k: rpre['reason'][k] for k in map(str, range(64))},
            'reason_post': {k: rpost['reason'][k] for k in map(str, range(64))},
            'reason_delta': reason_delta(rpre, rpost),
            'r_pre_total': rpre['total'], 'r_post_total': rpost['total'],
            'dev_pre': dpre, 'dev_post': dpost, 'dev_delta': dev_delta(dpre, dpost),
            'bbh_pre': bpre, 'bbh_post': bpost,
            'tcam_cnt_post': tcnt_post, 'e5': e5, 'e5_raw_len': len(e5raw),
            'natc': natc, 'dmesg': clean(dmgs),
            'tcam_del': tf_del, 'tcam_cnt_del': tcnt_del, 'dmem_del': dm_del,
            'pktmon': parse_pktmon(tag),
        })
        out['tcam_del_absent'] = ('readback_absent' in (tf_del.get('raw') or '') or tf_del.get('no_active'))
        note('REASON_DELTA: %s (total %d->%d r2=%d r16=%d r41=%d r56=%d r58=%d r12=%d r42=%d)' % (
            json.dumps(out['reason_delta'], sort_keys=True), out['r_pre_total'], out['r_post_total'],
            out['reason_delta'].get('2', 0), out['reason_delta'].get('16', 0), out['reason_delta'].get('41', 0),
            out['reason_delta'].get('56', 0), out['reason_delta'].get('58', 0),
            out['reason_delta'].get('12', 0), out['reason_delta'].get('42', 0)))
        note('DEV_DELTA: ' + json.dumps(out['dev_delta']))
        note('BBH_POST: ' + ' | '.join(bpost)[:400])
        note('TCAM_CNT_POST: ' + ' | '.join(tcnt_post['raw'])[:500])
        note('TCAM_DEL: absent=%s raw=%s' % (out['tcam_del_absent'], (tf_del.get('raw') or '')[:700]))
        note('TCAM_CNT_DEL: ' + ' | '.join(tcnt_del['raw'])[:400])
        c4d = dm_del['cfg'].get('4', {})
        note('DMEM_DEL_CORECFG: cfg4=%s cfg5=%s' % (c4d.get('cfg4'), c4d.get('cfg5')))
        for addr in ('0x1e80', '0x1ec0', '0x1f00', '0x1f40'):
            note('DMEM_DEL_SLOT %s: %s' % (addr, ' '.join(dm_del['slots'].get('4', {}).get(addr, [])[:8])))
        note('E5_ACTIVE: %d rows=%s' % (e5['active_reported'], json.dumps(e5['rows'])[:1500]))
        note('E5_TEST_MATCHES: %s' % json.dumps([m['row'] for m in e5['test_matches']])[:1200])
        for m in e5['test_matches']:
            ent = m['entry']
            note('E5_MATCH_DETAIL %s: compact=%s scratch=%s detail=%s ctx=%s' % (
                m['buf'], json.dumps(ent.get('compact')), json.dumps(ent.get('scratch')),
                json.dumps(ent.get('detail')), (ent.get('ctx128') or '')[:160]))
        note('NATC: ' + natc[:500])
        note('DMESG_KEY: ' + ' | '.join(clean(dmgs)[-10:])[:1200])
        pm = out['pktmon']
        note('PKTMON: %s' % json.dumps({k: pm.get(k) for k in ('exists', 'lines', 'blocks', 'udp_Tx', 'udp_Rx', 'rewrite_to_if20', 'rewrite_to_if14', 'test_rewrite')}))
        note('PKTMON_SAMPLES: ' + json.dumps({'rewrite': pm.get('sample_rewrite'), 'udp': pm.get('sample_udp')})[:800])
        results['tests'].append(out)

    # ---------------- final postcheck ----------------
    post = sh("uname -r; uptime; lsmod | grep xrdp; cat /proc/interrupts | grep -E 'm3|36:|39:' | head; cat /proc/cmdline; dmesg | grep -Ei 'Oops|BUG:|kernel panic|Call trace' | tail -10", 40, 'postcheck')
    pc = sh("dmesg | grep -Ei 'Oops|BUG:|kernel panic|Call trace' | wc -l", 20, 'postcheck-oops')
    save('postcheck-dmesg', sh("dmesg | grep -E 'p220|p218|tcam|e5_dump_pb: active|Oops|BUG|Call trace' | tail -80", 30, 'postcheck-dmesg-filter'))
    results['postcheck'] = clean(post)
    results['postcheck_oops_count'] = clean(pc)
    note('POSTCHECK: ' + ' | '.join(clean(post))[:1400])
    note('POSTCHECK_OOPS: ' + ' | '.join(clean(pc)))

    with open(logpath('results.json'), 'w') as f:
        json.dump(results, f, ensure_ascii=False, indent=2)
    note('DONE p220 tests=%d results=%s' % (len(results['tests']), logpath('results.json')))


if __name__ == '__main__':
    main()
