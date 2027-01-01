#!/usr/bin/env python3
# p221 TCAM single-variable matrix (T6,T1,T2,T3,T4a,T4b,T5)
# Board must already be booted TAG=p221. Serial + PS1 sender.
import os, re, sys, time, json, importlib.util

BASE = '/home/enthlinn/BGW320/port/owrt-test/p220_variant.py'
spec = importlib.util.spec_from_file_location('p220v', BASE)
p220 = importlib.util.module_from_spec(spec)
sys.argv = ['p221', 'f']
spec.loader.exec_module(p220)
sys.argv = ['p221']
p220.PREFIX = 'p221'

LOGDIR = '/home/enthlinn/BGW320/port/owrt-test/logs'
PS1 = r"C:\temp\m8-e3\p221-send.ps1"
POWERSHELL = '/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe'
DBG = '/sys/kernel/debug/xrdp_m3'
TCF = DBG + '/tcam_flow'
TCNT = DBG + '/tcam_cnt'
DMEM = DBG + '/rnr_dmem'
M2FC = DBG + '/m2_fc'
M2R = DBG + '/m2_reason'
BBH = DBG + '/bbh_cnt'
E5PB = DBG + '/e5_dump_pb'
CPUR = DBG + '/cpu_redirect'
PREFIX = 'p221'
os.makedirs(LOGDIR, exist_ok=True)
NOTES = []

def note(s):
    print(s, flush=True)
    NOTES.append(s)

def save(name, text):
    with open(os.path.join(LOGDIR, 'p221-' + name + '.txt'), 'w') as f:
        f.write(text)

def sh(cmd, timeout=60.0, name=None):
    return p220.sh(cmd, timeout, name)

def ps(cmd, timeout=220):
    return p220.base.ps(cmd, timeout)

def get_m2fc(name):
    txt = sh(f"dd if={M2FC} bs=32768 count=1 2>/dev/null > /tmp/p221-m2fc.txt; cat /tmp/p221-m2fc.txt", 60, 'p221-' + name)
    return p220.parse_m2fc(txt), txt

def get_m2r(name):
    txt = sh(f"cat {M2R}", 40, 'p221-' + name)
    return txt

def get_dev(name):
    txt = sh("grep -E 'm3lan0|m3lan1|m3lan4|m3sfp0|br-lan' /proc/net/dev", 25, 'p221-' + name)
    return p220.base.parse_dev(txt), txt

def get_bbh(name):
    txt = sh(f"cat {BBH}", 25, 'p221-' + name)
    return p220.base.parse_bbh(txt), txt

def get_tcf(name):
    txt = sh(f"cat {TCF}", 35, 'p221-' + name)
    return p220.base.parse_tcam_flow(txt), txt

def get_tcnt(name):
    txt = sh(f"cat {TCNT}", 25, 'p221-' + name)
    return p220.parse_tcam_cnt_raw(txt), txt

def get_dmesg(name):
    txt = sh("dmesg -c > /tmp/p221-dmesg-raw.txt; grep -E 'p221|p220|p218|tcam|ctx_decode|cpu_redirect|e5_dump_pb: (core|active)|Oops|BUG' /tmp/p221-dmesg-raw.txt | tail -120", 40, 'p221-' + name)
    return txt

def parse_e5_p221(text):
    bufs = {}
    active = 0
    for l in p220.clean(text):
        if 'e5_dump_pb: active=' in l:
            m = re.search(r'active=(\d+)', l)
            if m: active = int(m.group(1))
            continue
        m = re.search(r'e5_dump_pb: core=(\d+) buf=(\d+) corebase=(\S+) W0=(\S+) W1=(\S+) W2=(\S+) W3=(\S+) res2_be=(\S+) W0q=(\d+) W2tx=(\S+) done=(\d+) f24=(\d+) f58=(\S+) f59=(\d+) txidx=(\S+)', l)
        if m:
            k = (int(m.group(1)), int(m.group(2)))
            bufs.setdefault(k, {})['compact'] = {'W0':m.group(4),'W1':m.group(5),'W2':m.group(6),'W3':m.group(7),'res2_be':m.group(8),'W0q':int(m.group(9)),'W2tx':m.group(10),'done':int(m.group(11)),'f24':int(m.group(12)),'f58':m.group(13),'f59':int(m.group(14)),'txidx':m.group(15)}
            continue
        m = re.search(r'scan core=(\d+) buf=(\d+) res0\.\.7_be=([0-9a-f ]+?) scratch_key\[192\.\.223\]=([0-9a-f]+) scratch_res\[256\.\.277\]=([0-9a-f]+) ctx\[384\.\.511\]=([0-9a-f]+)', l)
        if m:
            k = (int(m.group(1)), int(m.group(2)))
            bufs.setdefault(k, {})['scan'] = {'res0..7_be':m.group(3).split(),'scratch_key':m.group(4),'scratch_res':m.group(5),'ctx384':m.group(6)}
            continue
        if 'scratch core=' in l:
            mm = re.search(r'scratch core=(\d+) buf=(\d+)', l)
            if mm:
                k = (int(mm.group(1)), int(mm.group(2)))
                ent = bufs.setdefault(k, {})
                sh_ = re.search(r'scr_hit(?:\(PD\+0x110 bit31\))?=(\d+)', l)
                sho = re.search(r'scr_hit_old[^=]*=(\d+)', l)
                nz = re.search(r'scr_key_nonzero=(\d+)', l)
                sk = re.search(r'scratch_key\[192\.\.223\]=([0-9a-f]+)', l)
                sr = re.search(r'scratch_res\[256\.\.277\]=([0-9a-f]+)', l)
                ent['scratch'] = {'scr_hit': int(sh_.group(1)) if sh_ else None,
                                  'scr_hit_old': int(sho.group(1)) if sho else None,
                                  'scr_key_nonzero': int(nz.group(1)) if nz else None,
                                  'scratch_key': sk.group(1) if sk else '', 'scratch_res': sr.group(1) if sr else ''}
            continue
        m = re.search(r'detail core=(\d+) buf=(\d+) res0\.\.7_be=([0-9a-f ]+?) res2_bits15_8=(\d+) res7_b31=(\d+) W0q9=(\d+) W2tx8=(\S+) W2done=(\d+)', l)
        if m:
            k = (int(m.group(1)), int(m.group(2)))
            bufs.setdefault(k, {})['detail'] = {'res0..7_be':m.group(3).split(),'res2_bits15_8':int(m.group(4)),'res7_b31':int(m.group(5)),'W0q9':int(m.group(6)),'W2tx8':m.group(7),'W2done':int(m.group(8))}
            continue
        m = re.search(r'ctx core=(\d+) buf=(\d+) ctx\[0\.\.127\]=([0-9a-f]+)', l)
        if m:
            k = (int(m.group(1)), int(m.group(2)))
            bufs.setdefault(k, {})['ctx128'] = m.group(3)
            continue
    return {'active_reported': active, 'buffers': {f'c{k[0]}b{k[1]}': v for k, v in sorted(bufs.items())}}

def e5_rows(e5):
    rows = []
    for name, e in e5['buffers'].items():
        sc = e.get('scan', {}); sr = e.get('scratch', {}); de = e.get('detail', {}); co = e.get('compact', {})
        key = (sc.get('scratch_key') or sr.get('scratch_key') or '')
        is_test = ('c0a801ab' in key or '3040' in key and 'd43c' in key or ('0a000002' in key))
        rows.append({'buf': name, 'is_test': is_test, 'key': key[:80], 'scr_key_nonzero': sr.get('scr_key_nonzero'),
                     'scr_hit': sr.get('scr_hit'), 'scr_hit_old': sr.get('scr_hit_old'),
                     'res7_b31': de.get('res7_b31'), 'res2_bits15_8': de.get('res2_bits15_8'),
                     'res2_be': co.get('res2_be'), 'res_hex': ' '.join(de.get('res0..7_be') or sc.get('res0..7_be') or [])[:200],
                     'scratch_res': (sr.get('scratch_res') or sc.get('scratch_res') or '')[:120],
                     'W0': co.get('W0'), 'W1': co.get('W1'), 'W0q': co.get('W0q'), 'done': co.get('done'), 'f24': co.get('f24')})
    return rows

def get_e5all(name):
    sh(f"echo all > {E5PB}", 25, 'p221-' + name + '-cmd')
    txt = sh(f"dd if={E5PB} bs=131072 count=1 2>/dev/null > /tmp/p221-e5all.txt; cat /tmp/p221-e5all.txt", 90, 'p221-' + name)
    e5 = parse_e5_p221(txt)
    dm = get_dmesg(name + '-dmesg-e5')
    sh(f"echo scan > {E5PB}", 15, 'p221-' + name + '-scanreset')
    return e5_rows(e5), txt, dm

def pktmon_general(tag, src_ip=None):
    wsl = '/mnt/c/temp/m8-e3/' + tag + '.txt'
    res = {'tag': tag, 'path': wsl, 'exists': os.path.exists(wsl), 'lines': 0, 'udp_Tx': 0, 'udp_Rx': 0,
           'test_rewrite': 0, 'rewrite_to_if20': 0, 'rewrite_to_if14': 0, 'sample_udp': [], 'sample_rewrite': []}
    if not res['exists']:
        return res
    try:
        with open(wsl, 'r', encoding='utf-16', errors='replace') as f:
            h = None; body = []
            def proc(header, b):
                dm = re.search(r'方向 (Rx|Tx)', header); direction = dm.group(1) if dm else '?'
                pat = r'UDP, length 16' if not src_ip else re.escape(src_ip) + r'\.12352\s*>\s*10\.0\.0\.2\.54332: UDP'
                if (src_ip and re.search(re.escape(src_ip)+r'\.12352\s*>\s*10\.0\.0\.2\.54332: UDP', b)) or (not src_ip and re.search(r'192\.168\.1\.171\.12352\s*>\s*10\.0\.0\.2\.54332: UDP', b)):
                    res['udp_' + direction] += 1
                    if len(res['sample_udp']) < 2: res['sample_udp'].append('['+direction+'] '+b[:300].replace('\n',' | '))
                if re.search(r'20-78-52-C9-7D-3C\s*>\s*00-E0-1A-5C-24-A6', b, re.I):
                    res['rewrite_to_if20'] += 1
                    if '10.0.0.2.54332' in b: res['test_rewrite'] += 1
                    if len(res['sample_rewrite']) < 2: res['sample_rewrite'].append('['+direction+'] '+b[:400].replace('\n',' | '))
                if re.search(r'00-E0-1A-5C-24-A6\s*>\s*20-78-52-C9-7D-3C', b, re.I):
                    res['rewrite_to_if14'] += 1
                    if '10.0.0.2.54332' in b: res['test_rewrite'] += 1
            for ln in f:
                res['lines'] += 1
                if ln.startswith('['):
                    if h is not None: proc(h, ''.join(body))
                    h = ln; body = []
                elif h is not None:
                    if len(body) < 120: body.append(ln)
            if h is not None: proc(h, ''.join(body))
    except Exception as e:
        res['error'] = repr(e)
    return res

def extract_tcam(text):
    d = {}
    lines = p220.clean(text)
    d['lines'] = [l for l in lines if 'tcam_flow last' in l or 'ctx_decode' in l]
    for l in lines:
        m = re.search(r'ctx=((?:[0-9a-fA-F]{8}\s+){3}[0-9a-fA-F]{8})', l)
        if m and 'ctx' not in d:
            ws = m.group(1).split(); d['ctx'] = ' '.join(ws); d['w0'] = ws[0]; d['w1'] = ws[1]; d['w2'] = ws[2]; d['w3'] = ws[3]
        if 'ctx_decode' in l:
            d['ctx_decode'] = l
            for k in ('queue','policer_en','trap_reason','flow_based_forward','no_fwd_action','no_fwd','pbit_to_q','tc_to_q','to_lan','flow_or_port','cntr_id'):
                mm = re.search(r'\b' + k + r'=([0-9a-fA-Fx-]+)', l)
                if mm: d[k] = mm.group(1)
        if 'forw_mode=' in l:
            mm = re.search(r'forw_mode=(\d+)\((\w+)\)', l)
            if mm: d['forw_mode'] = mm.group(1) + '(' + mm.group(2) + ')'
        if 'action=' in l:
            mm = re.search(r'action=(\d+)\(([^)]+)\)', l)
            if mm: d['action'] = mm.group(1) + '(' + mm.group(2) + ')'
        if 'trap=' in l:
            mm = re.search(r'trap=(\d+)\(([^)]+)\)', l)
            if mm: d['trap'] = mm.group(1) + '(' + mm.group(2) + ')'
    return d

def do_send(tag, idx, srcip, count, wait_ms, mode='route77', dstip='10.0.0.2'):
    cmd = (f"& '{PS1}' -Idx {idx} -SrcIp '{srcip}' -DstIp '{dstip}' -SrcPort 12352 -DstPort 54332 "
           f"-Count {count} -WaitMs {wait_ms} -Tag '{tag}' -Mode '{mode}'")
    out = ps(cmd, 120)
    save(tag + '-ps1', out)
    stats = p220.base.parse_ps_stats(out)
    return out, stats

def run_test(name, addcmd, count=30, idx=14, srcip='192.168.1.171', wait_ms=18000, mode='route77', pkt_baseline_src=None, do_dmem=False):
    t0 = time.time()
    sh(f"echo del > {TCF}", 20, 'p221-' + name + '-del-pre')
    sh("dmesg -c >/dev/null", 15, 'p221-' + name + '-dmesg-clear-pre')
    rpre, _ = get_m2fc(name + '-m2fc-pre')
    dpre, _ = get_dev(name + '-dev-pre')
    bpre, _ = get_bbh(name + '-bbh-pre')
    add_txt = sh(f"echo '{addcmd}' > {TCF}", 25, 'p221-' + name + '-add-cmd')
    tcf_add, raw_add = get_tcf(name + '-tcam-add')
    dmesg_add = sh("dmesg | grep -E 'tcam_flow|ctx_decode|p221|p218|ERROR|invalid' | tail -30", 30, 'p221-' + name + '-dmesg-add')
    tinfo = extract_tcam(raw_add + '\n' + dmesg_add)
    dmem_add = None
    if do_dmem:
        dm, dmraw = p220.get_dmem('p221-' + name + '-dmem-add')
        dmem_add = dm
    sh("dmesg -c >/dev/null", 15, 'p221-' + name + '-dmesg-clear-pre-send')
    ps_out, ps_stats = do_send('p221-' + name, idx, srcip, count, wait_ms, mode)
    time.sleep(1.5)
    rpost, _ = get_m2fc(name + '-m2fc-post')
    dpost, _ = get_dev(name + '-dev-post')
    bpost, _ = get_bbh(name + '-bbh-post')
    e5rows, e5raw, e5dmesg = get_e5all(name + '-e5all')
    tcf_post, raw_post = get_tcf(name + '-tcam-post')
    tcnt, _ = get_tcnt(name + '-tcamcnt')
    dmesg_send = sh("dmesg | grep -E 'p221|p220|p218|tcam|ctx_decode|e5_dump_pb|Oops|BUG' | tail -120", 35, 'p221-' + name + '-dmesg-send')
    del_out = sh(f"echo del > {TCF}", 25, 'p221-' + name + '-del-cmd')
    tcf_del, raw_del = get_tcf(name + '-tcam-del')
    tcnt_del, _ = get_tcnt(name + '-tcamcnt-del')
    out = {'name': name, 'addcmd': addcmd, 'add_resp': p220.clean(add_txt), 'tcam_add': tcf_add,
           'tcam_add_extract': tinfo, 'dmesg_add': p220.clean(dmesg_add), 'dmem_add': dmem_add,
           'reason_pre_total': rpre['total'], 'reason_post_total': rpost['total'],
           'reason_delta': p220.reason_delta(rpre, rpost),
           'reason_delta_full': {str(i): rpost['reason'][str(i)] - rpre['reason'][str(i)] for i in range(64) if rpost['reason'][str(i)] != rpre['reason'][str(i)]},
           'dev_delta': p220.dev_delta(dpre, dpost), 'bbh_pre': bpre, 'bbh_post': bpost,
           'e5_rows': e5rows, 'e5_raw_len': len(e5raw), 'e5_dmesg': p220.clean(e5dmesg),
           'tcam_post': tcf_post, 'tcam_post_extract': extract_tcam(raw_post),
           'tcam_del': tcf_del, 'tcam_del_noactive': tcf_del.get('no_active'),
           'tcam_cnt': tcnt, 'ps_stats': ps_stats, 'ps_out': ps_out,
           'pktmon': pktmon_general('p221-' + name, pkt_baseline_src),
           'dmesg_send': p220.clean(dmesg_send), 'elapsed': round(time.time() - t0, 1)}
    note('=== %s ===' % name)
    note('ADD: ' + addcmd)
    note('ADD_RESP: ' + ' | '.join(out['add_resp'])[:600])
    note('TCAM_ADD_EXTRACT: ' + json.dumps(tinfo, ensure_ascii=False)[:1200])
    note('DMESG_ADD: ' + ' | '.join(out['dmesg_add'])[:1200])
    note('REASON_DELTA: ' + json.dumps(out['reason_delta'], sort_keys=True) + ' total %d->%d' % (rpre['total'], rpost['total']))
    note('DEV_DELTA: ' + json.dumps(out['dev_delta']))
    note('BBH_POST: ' + ' | '.join(bpost)[:500])
    note('PS_STATS: ' + str(ps_stats))
    note('E5_ROWS: ' + json.dumps(e5rows, ensure_ascii=False)[:2000])
    note('PKTMON: ' + json.dumps({k: out['pktmon'].get(k) for k in ('exists','lines','udp_Tx','udp_Rx','test_rewrite','rewrite_to_if20','rewrite_to_if14')}))
    note('PKTMON_SAMPLES: ' + json.dumps({'udp': out['pktmon'].get('sample_udp'), 'rewrite': out['pktmon'].get('sample_rewrite')})[:700])
    note('TCAM_DEL: no_active=%s raw=%s' % (tcf_del.get('no_active'), (raw_del or '')[:500]))
    note('TCAM_CNT: ' + ' | '.join(tcnt.get('raw', []))[:500])
    note('DMESG_SEND: ' + ' | '.join(out['dmesg_send'])[-1200:])
    return out

def main():
    p220.init_echo_off()
    res = {'prefix': PREFIX, 'tests': [], 'notes': NOTES}
    boot = sh("uname -r; cat /proc/cmdline; echo ===DM; dmesg | grep -E 'p221|p218|tcam|force_ic|loaded' | tail -80", 45, 'p221-bootcheck')
    note('BOOT: ' + ' | '.join(p220.clean(boot))[:1400])
    ov = sh("grep xrdp_m3_probe /etc/modules.d/60-xrdp-m3", 20, 'p221-overlay')
    note('OVERLAY: ' + ' | '.join(p220.clean(ov))[:1000])
    mk = sh("dmesg | grep -E 'm3-2027-01-01-p221|p221 loaded|p221' | tail -20", 25, 'p221-marker')
    note('MARKER: ' + ' | '.join(p220.clean(mk))[:1000])
    tcf0, _ = get_tcf('base-tcam')
    note('TCAM_BASE: ' + (tcf0.get('env') or '')[:400] + ' no_active=' + str(tcf0.get('no_active')))
    cp0 = sh(f"cat {CPUR}", 25, 'p221-base-cpu-redirect')
    note('CPU_REDIRECT_BASE: ' + ' | '.join(p220.clean(cp0))[:1000])
    r0, _ = get_m2fc('base-m2fc')
    note('BASE_REASON: total=%d r2=%d r16=%d r41=%d r56=%d r58=%d r60=%d' % (r0['total'], r0['r2'], r0['r16'], r0['r41'], r0['reason'].get('56',0), r0['reason'].get('58',0), r0['reason'].get('60',0)))
    note('BASE_CFG: ' + r0['cfg'][:700])
    tcnt0, _ = get_tcnt('base-tcamcnt')
    note('TCAM_CNT_BASE: ' + ' | '.join(tcnt0.get('raw', []))[:500])

    # T6
    res['tests'].append(run_test('T6', 'add table=5 match=0 in_vport=1 action=host trap=flow', 30, 14, '192.168.1.171', 18000, 'route77'))
    # T1 trap 0 and 4, 10 packets each
    res['tests'].append(run_test('T1-trap0', 'add table=5 match=0 in_vport=1 proto=17 action=host trap=0', 10, 14, '192.168.1.171', 12000, 'route77'))
    res['tests'].append(run_test('T1-trap4', 'add table=5 match=0 in_vport=1 proto=17 action=host trap=4', 10, 14, '192.168.1.171', 12000, 'route77'))
    # T2 forward flow/pkt
    res['tests'].append(run_test('T2-flow', 'add table=5 match=0 in_vport=1 action=fwd forw_mode=flow', 30, 14, '192.168.1.171', 18000, 'route77'))
    res['tests'].append(run_test('T2-pkt', 'add table=5 match=0 in_vport=1 action=fwd forw_mode=pkt', 30, 14, '192.168.1.171', 18000, 'route77'))
    # T3 drop
    res['tests'].append(run_test('T3-drop', 'add table=5 match=0 in_vport=1 action=drop', 30, 14, '192.168.1.171', 18000, 'route77'))
    # T4a table4 in=2 from if20 with temp 10.0.0.1
    note('T4a host prep: add 10.0.0.1/24 on if20')
    prep = ps("Get-NetRoute -DestinationPrefix '10.0.0.2/32' -ErrorAction SilentlyContinue | Remove-NetRoute -Confirm:$false -ErrorAction SilentlyContinue; New-NetIPAddress -InterfaceIndex 20 -IPAddress 10.0.0.1 -PrefixLength 24 -ErrorAction SilentlyContinue | Out-Null; (Get-NetIPAddress -InterfaceIndex 20 -AddressFamily IPv4 | Select IPAddress,PrefixLength | Format-Table -Auto | Out-String)", 60)
    note('T4A_IP_PREP: ' + prep[:500])
    res['tests'].append(run_test('T4a', 'add table=4 match=0 in_vport=2 src=10.0.0.1 dst=10.0.0.2 sport=12352 dport=54332 proto=17 action=host trap=flow', 30, 20, '10.0.0.1', 18000, 'direct', '10.0.0.1'))
    clean = ps("Remove-NetIPAddress -InterfaceIndex 20 -IPAddress 10.0.0.1 -Confirm:$false -ErrorAction SilentlyContinue; Remove-NetNeighbor -InterfaceIndex 20 -IPAddress 10.0.0.2 -Confirm:$false -ErrorAction SilentlyContinue; Write-Output T4A_CLEANED", 60)
    note('T4A_CLEANUP: ' + clean.strip()[:300])
    # T4b table4 in=1 from if14
    res['tests'].append(run_test('T4b', 'add table=4 match=0 in_vport=1 action=host trap=flow', 30, 14, '192.168.1.171', 18000, 'route77'))
    # T5 cpu_redirect
    sh(f"echo del > {TCF}", 20, 'p221-T5-del')
    cp_b = sh(f"cat {CPUR}", 25, 'p221-T5-cpu-redirect-before')
    sh(f"echo 1 > {CPUR}", 25, 'p221-T5-echo1')
    cp_1 = sh(f"cat {CPUR}", 25, 'p221-T5-cpu-redirect-1')
    sh(f"echo 2 > {CPUR}", 25, 'p221-T5-echo2')
    cp_2 = sh(f"cat {CPUR}", 25, 'p221-T5-cpu-redirect-2')
    sh(f"echo 0 > {CPUR}", 25, 'p221-T5-echo0')
    cp_0 = sh(f"cat {CPUR}", 25, 'p221-T5-cpu-redirect-0')
    res['t5'] = {'before': p220.clean(cp_b), 'echo1': p220.clean(cp_1), 'echo2': p220.clean(cp_2), 'echo0': p220.clean(cp_0)}
    note('T5_BEFORE: ' + ' | '.join(res['t5']['before'])[:900])
    note('T5_ECHO1: ' + ' | '.join(res['t5']['echo1'])[:900])
    note('T5_ECHO2: ' + ' | '.join(res['t5']['echo2'])[:900])
    note('T5_ECHO0: ' + ' | '.join(res['t5']['echo0'])[:900])
    # final cleanup / postcheck
    sh(f"echo del > {TCF}", 20, 'p221-final-del')
    post = sh("uname -r; uptime; lsmod | grep xrdp; cat /proc/interrupts | grep -E 'm3|36:|39:' | head; cat /proc/cmdline; dmesg | grep -Ei 'Oops|BUG:|kernel panic|Call trace' | tail -10", 45, 'postcheck')
    pc = sh("dmesg | grep -Ei 'Oops|BUG:|kernel panic|Call trace' | wc -l", 20, 'postcheck-oops')
    res['postcheck'] = p220.clean(post); res['postcheck_oops_count'] = p220.clean(pc)
    note('POSTCHECK: ' + ' | '.join(res['postcheck'])[:1400])
    note('POSTCHECK_OOPS: ' + ' | '.join(res['postcheck_oops_count']))
    with open(os.path.join(LOGDIR, 'p221-results.json'), 'w') as f:
        json.dump(res, f, ensure_ascii=False, indent=2)
    note('DONE p221 tests=%d results=%s' % (len(res['tests']), os.path.join(LOGDIR, 'p221-results.json')))

if __name__ == '__main__':
    main()
