#!/usr/bin/env python3
"""p225 board test harness.

Modes:
  prep
  boot --tag p225h --elf k618p225h.elf --dtb k618p225h.dtb --prefix p225h
  bootcheck --prefix p225h
  sfp-ab --prefix p225h
  storm --prefix p225s
  aging --prefix p225s [--timeout 420]
  eq --prefix p225
  finish --prefix p225h
All board access assumes board is already booted for the variant; cold boot is via boot mode.
"""
import argparse, json, os, re, subprocess, sys, time, importlib.util

HERE = '/home/enthlinn/BGW320/port/owrt-test'
sys.path.insert(0, HERE)
import p224_round as pr
import p224_supp as sup

P125 = HERE + '/p125_boot.py'
TFT = '/mnt/c/tftproot'
DBG = pr.DBG
IFS = pr.IFS
EXPECT = {
    'p225h': {'elf': 'k618p225h.elf', 'md5': '33c5ba2aa92a2e9847969aec477b796b', 'marker': 'p224 loaded', 'lan_only': 0},
    'p225a': {'elf': 'k618p225a.elf', 'md5': 'd52ac7a136db2e03082a47b953067c80', 'marker': 'p224 loaded', 'lan_only': 0},
    'p225s': {'elf': 'k618p225s.elf', 'md5': 'ef25b0094953fe2c9be576e4be22521a', 'marker': 'p225 loaded', 'lan_only': 1},
    'p225':  {'elf': 'k618p225.elf',  'md5': '36c38392fa8b678a6176d15fbb1e5ed1', 'marker': 'p225 loaded', 'lan_only': 0},
}

def P(p): sup.set_prefix(p)

def clean(t): return sup.clean(t)

def save(name, txt):
    pr.save(name, txt)

def sh(c, t=30, name='cmd'):
    return pr.sh(c, t, name)

def parse_m2reason(raw):
    return sup.m2reason_parse(raw)

def snap(name):
    dev_t = sh("grep -E 'm3lan0|m3lan1|m3lan4|m3sfp0|br-lan|wl0|wl1|wl2' /proc/net/dev", 20, name+'-dev')
    irq_t = sh("grep -E '^ *(36|39|40|52|53|54):' /proc/interrupts", 20, name+'-irq')
    cpu_t = sh("cat /proc/stat", 20, name+'-cpu')
    arl_t = sh('cat ' + DBG + '/arl_dump', 25, name+'-arl')
    m2fc_t = sh('dd if=' + DBG + '/m2_fc bs=32768 count=1 2>/dev/null', 35, name+'-m2fc-section')
    dev = pr.netdev_parse(dev_t)
    irq = pr.irq_parse(irq_t)
    cpu = pr.cpu_parse(cpu_t).get('cpu', {})
    arl = pr.parse_arl(arl_t)
    mr_counts, mr_full = parse_m2reason(m2fc_t)
    mr_nz = {str(k): v for k, v in (mr_counts or {}).items() if v}
    cfg = [l for l in m2fc_t.splitlines() if ('m2_fc cfg' in l or 'm2_fc:' in l)][:3]
    return {'dev': dev, 'irq': irq, 'cpu': cpu, 'arl': pr.compact_arl(arl),
            'arl_cfg': arl.get('cfg_lines', []) if isinstance(arl, dict) else [],
            'arl_age': {k: arl.get(k) for k in ('age_ticks','age_kept','age_removed','age_errors','arl_age_sec')},
            'm2reason': {'counts': mr_nz, 'total': sum(mr_nz.values()), 'full': mr_full},
            'm2fc_cfg': cfg, 'm2fc_raw_len': len(m2fc_t or '')}

def dev_delta(a, b):
    out = {}
    for k in b:
        if k in a:
            out[k] = {f: b[k][f] - a[k][f] for f in b[k]}
    return out

def irq_delta(a, b):
    return {k: b.get(k, 0) - a.get(k, 0) for k in ('36','39','40','52','53','54')}

def host_stats_delta(a, b):
    return {k: b.get(k, 0) - a.get(k, 0) for k in ('rxP','rxB','txP','txB','rxUni','rxBC','rxMC')}

def m2reason_delta(a, b):
    ca, cb = a.get('counts', {}), b.get('counts', {})
    keys = set(ca) | set(cb)
    d = {}
    for k in keys:
        dv = cb.get(k, 0) - ca.get(k, 0)
        if dv:
            d[k] = dv
    return d

def do_prep(args):
    P('p225')
    out = {}
    for tag, e in EXPECT.items():
        paths = {}
        for kind in ('elf', 'dtb'):
            pth = os.path.join(TFT, e['elf'].replace('.elf', '.' + kind))
            paths[kind] = pth
        h = sup.pr.ps_file  # not used
        import hashlib
        elf = paths['elf']; dtb = paths['dtb']
        def md5(p):
            h = hashlib.md5()
            with open(p, 'rb') as f:
                for b in iter(lambda: f.read(1<<20), b''):
                    h.update(b)
            return h.hexdigest()
        out[tag] = {'elf': elf, 'elf_exists': os.path.exists(elf), 'elf_md5': md5(elf) if os.path.exists(elf) else None,
                    'dtb': dtb, 'dtb_exists': os.path.exists(dtb), 'dtb_md5': md5(dtb) if os.path.exists(dtb) else None}
        print(tag, out[tag], flush=True)
    save('prep-artifacts', json.dumps(out, indent=2))
    # copy host scripts
    try:
        sup.cp_scripts()
    except Exception as e:
        print('cp_scripts', e)
    hb = pr.host_baseline('prep-host')
    print(hb[:1500], flush=True)
    save('prep-summary', json.dumps(out, indent=2))
    return out

def do_boot(args):
    P(args.prefix)
    try:
        sup.cp_scripts()
    except Exception as e:
        print('cp_scripts', e)
    env = dict(os.environ, TAG=args.tag, ELF=args.elf, DTB=args.dtb, IFINDEX='20', SET_PORT='1')
    r = subprocess.run(['python3', P125], env=env, capture_output=True, text=True, timeout=750)
    txt = (r.stdout or '') + (r.stderr or '')
    save('boot-run', txt)
    print('BOOT rc=%s tail=%s' % (r.returncode, txt[-700:]), flush=True)
    ok = sup.wait_shell(70)
    print('WAIT_SHELL', ok, flush=True)
    t = sh('uname -r; cat /proc/cmdline; uptime', 40, 'boot-id')
    print('BOOT_ID', clean(t), flush=True)
    return {'rc': r.returncode, 'ok': ok, 'id': clean(t)}

def do_bootcheck(args):
    P(args.prefix)
    e = EXPECT.get(args.prefix, {})
    out = {}
    out['id'] = sh('uname -r; cat /proc/cmdline; uptime', 35, 'boot-id')
    out['overlay'] = sh('grep xrdp_m3_probe /etc/modules.d/60-xrdp-m3', 20, 'boot-overlay')
    out['loaded'] = sh("dmesg | grep -Ei 'm3-.*loaded|p224.*loaded|p225.*loaded|xrdp_m3.*loaded|dp3b loaded|lan_only|sfp_arl|sfp_bridge|bridge sync|bridge hash|fdb_skip|nonmember' | tail -120", 30, 'boot-loaded')
    out['params'] = sh("for f in /sys/module/xrdp_m3_probe/parameters/*; do echo $f=$(cat $f 2>/dev/null); done", 25, 'boot-params')
    out['dbglist'] = sh('ls ' + DBG, 15, 'boot-dbglist')
    out['arl_before'] = sh('cat ' + DBG + '/arl_dump', 25, 'boot-arl-before')
    out['m2fc_head'] = sh('dd if=' + DBG + '/m2_fc bs=32768 count=1 2>/dev/null | grep -E "m2_fc cfg|m2_reason full"', 35, 'boot-m2fc-head')
    out['dmesg_oops'] = sh("dmesg | grep -Ei 'Oops|BUG:|Kernel panic' | tail -10; echo ===COUNT; dmesg | grep -Ec 'Oops|BUG:' || true", 20, 'boot-oops')
    out['mmc'] = sh("grep -i mmc /proc/mounts; grep -i mmcblk /proc/cmdline; echo ===DEV; ls /dev/mmcblk* 2>&1 | head", 20, 'boot-mmc')
    # SFP attach & state
    out['sfp_setup'] = pr.sfp_setup('sfpsetup', expect=True)
    out['learn'] = pr.learn_hosts('boot')
    out['hygiene_boot'] = pr.dmesg_hygiene('bothyg')
    out['m1vport'] = sh('cat ' + DBG + '/m1_vport', 20, 'boot-m1vport')
    out['m1bridge'] = sh('cat ' + DBG + '/m1_bridge', 20, 'boot-m1bridge')
    out['arl_after'] = sh('cat ' + DBG + '/arl_dump', 25, 'boot-arl-after')
    save(args.prefix + '-bootcheck-all', json.dumps(out, indent=2))
    # print concise
    print('ID:', clean(out['id']), flush=True)
    print('OVERLAY:', clean(out['overlay']), flush=True)
    print('LOADED:', ' | '.join(clean(out['loaded'])[-3000:].splitlines()[-12:]), flush=True)
    print('SFP_SETUP ok=%s members=%s iso=%s lan_only=%s master=%s carrier=%s' % (
        out['sfp_setup'].get('ok'), out['sfp_setup'].get('members'), out['sfp_setup'].get('iso'),
        out['sfp_setup'].get('lan_only'), out['sfp_setup'].get('master'), out['sfp_setup'].get('carrier')), flush=True)
    print('HYGIENE:', out['hygiene_boot'], flush=True)
    print('LEARN:', out['learn'].get('entries'), out['learn'].get('has_if'), flush=True)
    return out

def storm_counts(name):
    t = sh("echo ===SKIP; dmesg | grep -c 'skip add nonmember' || true; echo ===ARLTAG; dmesg | grep -c 'ARL add:.*tag=fdb' || true; echo ===BRFDB; dmesg | grep -c 'bridge_fdb' || true; echo ===SKIPANY; dmesg | grep -c 'skip.*nonmember' || true; echo ===MARKER; dmesg | grep -c 'p225 loaded' || true; echo ===DMESGSZ; dmesg | wc -c", 25, name+'-counts')
    save(name + '-counts', t)
    d = {}
    cur = None
    for l in t.splitlines():
        if l.startswith('==='):
            cur = l.strip('=')
            d[cur] = []
        elif cur:
            d[cur].append(l.strip())
    out = {k: (v[0] if v else '') for k, v in d.items()}
    arl = sh('cat ' + DBG + '/arl_dump | grep -oE "fdb_skip_nonmember=[0-9]+|members=0x[0-9a-f]+|lan_only=[0-9]+|age_ticks=[0-9]+|age_kept=[0-9]+|age_removed=[0-9]+" | head -20', 25, name+'-arlcfg')
    save(name + '-arlcfg', arl)
    return {'counts': out, 'arlcfg': clean(arl), 'raw': t}

def do_sfp_ab(args):
    P(args.prefix)
    out = {}
    # ensure SFP attached (idempotent)
    out['setup'] = pr.sfp_setup('ab-setup', expect=True)
    out['learn'] = pr.learn_hosts('ab')
    hs = {i: pr.adapter_stats(i) for i in (20, 27)}
    out['host_before'] = hs
    s0 = snap('ab-before')
    out['before'] = s0
    # Direction A: if27 -> if20 (30 x 64B UDP; dst if20 MAC, fake IP .231)
    rA = pr.run_udp('ab-27to20', 27, IFS[27][1], 20, '00-E0-1A-5C-24-A6', '192.168.1.231', packets=30, interval_ms=10, payload=64, timeout=60)
    time.sleep(1.5)
    s1 = snap('ab-after27to20'); hs1 = {i: pr.adapter_stats(i) for i in (20, 27)}
    out['send27to20'] = {'rc': rA['rc'], 'send': rA['send'], 'stats': rA['stats']}
    out['after27to20'] = s1
    out['host_after27to20'] = hs1
    out['delta27to20'] = {
        'dev': dev_delta(s0['dev'], s1['dev']), 'irq': irq_delta(s0['irq'], s1['irq']),
        'm2reason': m2reason_delta(s0['m2reason'], s1['m2reason']),
        'host20': host_stats_delta(hs[20], hs1[20]), 'host27': host_stats_delta(hs[27], hs1[27])}
    # Direction B: if20 -> if27 (30 x 64B UDP; dst if27 MAC/IP)
    rB = pr.run_udp('ab-20to27', 20, IFS[20][1], 27, IFS[27][2], '192.168.1.101', packets=30, interval_ms=10, payload=64, timeout=60)
    time.sleep(1.5)
    s2 = snap('ab-after20to27'); hs2 = {i: pr.adapter_stats(i) for i in (20, 27)}
    out['send20to27'] = {'rc': rB['rc'], 'send': rB['send'], 'stats': rB['stats']}
    out['after20to27'] = s2
    out['host_after20to27'] = hs2
    out['delta20to27'] = {
        'dev': dev_delta(s1['dev'], s2['dev']), 'irq': irq_delta(s1['irq'], s2['irq']),
        'm2reason': m2reason_delta(s1['m2reason'], s2['m2reason']),
        'host20': host_stats_delta(hs1[20], hs2[20]), 'host27': host_stats_delta(hs1[27], hs2[27])}
    # CPU idle over test window + 3s explicit sample
    out['cpu_window'] = pr.cpu_delta(s0['cpu'], s2['cpu'])
    c0 = sh('head -1 /proc/stat', 15, 'ab-cpu0'); sh('sleep 3', 10, 'ab-sleep'); c1 = sh('head -1 /proc/stat', 15, 'ab-cpu1')
    out['cpu_idle_3s'] = pr.cpu_delta(pr.cpu_parse(c0).get('cpu', {}), pr.cpu_parse(c1).get('cpu', {}))
    out['dmesg'] = sh("dmesg | grep -Ei 'p225 loaded|p224 loaded|dp3b loaded|lan_only|sfp_arl|sfp_bridge|bridge hash|skip.*nonmember|bridge_fdb|fdb|m3sfp0|vport_cfg\\[0\\]' | tail -100", 25, 'ab-dmesg')
    out['m1bridge'] = sh('cat ' + DBG + '/m1_bridge', 25, 'ab-m1bridge')
    out['arl'] = sh('cat ' + DBG + '/arl_dump', 25, 'ab-arl-last')
    out['hygiene'] = pr.dmesg_hygiene('abhyg')
    save(args.prefix + '-sfp-ab-result', json.dumps(out, indent=2))
    d1 = out['delta27to20']; d2 = out['delta20to27']
    print('SFP_AB %s setup_ok=%s members=%s iso=%s' % (args.prefix, out['setup'].get('ok'), out['setup'].get('members'), out['setup'].get('iso')), flush=True)
    for tag, d in (('27->20', d1), ('20->27', d2)):
        dd = d['dev']; sfp_rx = (dd.get('m3sfp0') or {}).get('rxP'); sfp_tx = (dd.get('m3sfp0') or {}).get('txP')
        lan1_rx = (dd.get('m3lan1') or {}).get('rxP'); lan1_tx = (dd.get('m3lan1') or {}).get('txP')
        print('  %s dev m3sfp0 rx/tx=%s/%s m3lan1 rx/tx=%s/%s irq=%s m2reason_delta=%s host20=%s host27=%s' % (
            tag, sfp_rx, sfp_tx, lan1_rx, lan1_tx, d['irq'], d['m2reason'], d['host20'], d['host27']), flush=True)
    print('  r58 before=%s after27=%s after20=%s freq_counts_27=%s freq_counts_20=%s' % (
        (out['before']['m2reason']['counts'].get('58')), (s1['m2reason']['counts'].get('58')), (s2['m2reason']['counts'].get('58')),
        d1['m2reason'].get('58'), d2['m2reason'].get('58')), flush=True)
    print('  CPU window=%s idle3s=%s' % (out['cpu_window'], out['cpu_idle_3s']), flush=True)
    print('  DMESG_KEY:', ' | '.join(clean(out['dmesg'])[-2500:].splitlines()[-15:]), flush=True)
    print('  HYGIENE:', out['hygiene'], flush=True)
    return out

def do_storm(args):
    P(args.prefix)
    out = {}
    out['counts0'] = storm_counts('storm-before')
    out['bootcheck'] = do_bootcheck(args)
    out['counts1'] = storm_counts('storm-afterboot')
    # p224-like traffic: mgmt + perf pairs + sfp + fdb (run_default without boot/postcheck; prefix already set)
    r = pr.run_default(args.prefix, ['mgmt', 'perf', 'sfp', 'fdb'], expect_sfp_bridge=True)
    out['run'] = {k: v for k, v in r.items() if k in ('management', 'pairs', 'sfp', 'fdb', 'hygiene_perf')}
    out['counts2'] = storm_counts('storm-aftertraffic')
    out['arl_after_traffic'] = sh('cat ' + DBG + '/arl_dump', 25, 'storm-arl-after')
    out['dmesg_storm'] = sh("dmesg | grep -Ei 'fdb|arl_age|aged|bridge_fdb|skip|nonmember|bridge sync|m3sfp0|lan_only|p225 loaded' | tail -100", 25, 'storm-dmesg')
    out['hygiene'] = pr.dmesg_hygiene('stormhyg')
    save(args.prefix + '-storm-result', json.dumps(out, indent=2))
    print('COUNTS0', out['counts0']['counts'], out['counts0']['arlcfg'], flush=True)
    print('COUNTS1', out['counts1']['counts'], out['counts1']['arlcfg'], flush=True)
    print('COUNTS2', out['counts2']['counts'], out['counts2']['arlcfg'], flush=True)
    print('HYGIENE', out['hygiene'], flush=True)
    for pn, pv in (r.get('pairs') or {}).items():
        s = pv.get('sample') or {}
        print('PAIR', pn, 'sample_cpu', s.get('cpu_delta'), 'irq', pv.get('board_irq_delta_total'),
              'hostdelta', (pv.get('host_stats_delta') or {}).get('dstRxAllPkts'), flush=True)
    return out

def do_aging(args):
    P(args.prefix)
    out = {}
    out['counts_before'] = storm_counts('aging-counts-before')
    out['hygiene_before'] = pr.dmesg_hygiene('aging-hyg-before')
    out['setup'] = pr.sfp_setup('aging-setup', expect=True)
    out['learn'] = pr.learn_hosts('aging')
    out['counts_after_learn'] = storm_counts('aging-counts-afterlearn')
    res = pr.aging_test(timeout=args.timeout, interval=20)
    out['aging'] = res
    out['counts_after'] = storm_counts('aging-counts-after')
    out['hygiene_after'] = pr.dmesg_hygiene('aging-hyg-after')
    out['dmesg_marker'] = sh("dmesg | grep -Ei 'p225 loaded|m3-.*loaded' | head -5", 20, 'aging-marker')
    out['dmesg_age'] = sh("dmesg | grep -Ei 'arl_age|aged|removed|skip.*nonmember|bridge_fdb|ARL add' | tail -60", 25, 'aging-dmesg-age')
    save(args.prefix + '-aging-result', json.dumps(out, indent=2))
    ag = res
    print('AGING target=%s before=%s removed_seen=%s removed_at=%s elapsed=%s bridge_deleted=%s' % (
        ag.get('target'), ag.get('target_in_arl_before'), ag.get('removed_seen'), ag.get('removed_at'), ag.get('elapsed'), ag.get('bridge_deleted')), flush=True)
    print('AGING age0=%s last_age=%s relearn=%s' % (ag.get('age0'), (ag.get('last') or {}).get('age'), (ag.get('relearn') or {}).get('has_if')), flush=True)
    print('COUNTS before', out['counts_before']['counts'], 'after', out['counts_after']['counts'], flush=True)
    print('ARLCFG after', out['counts_after']['arlcfg'], flush=True)
    print('DMESG_MARKER', clean(out['dmesg_marker']), flush=True)
    print('HYGIENE_AFTER', out['hygiene_after'], flush=True)
    return out

def do_eq(args):
    P(args.prefix)
    out = {}
    out['counts0'] = storm_counts('eq-before')
    out['bootcheck'] = do_bootcheck(args)
    out['counts1'] = storm_counts('eq-afterboot')
    out['pairs'] = {}
    for name, si, di, dur, ss in (('eq-14-20',14,20,8,5), ('eq-12-20',12,20,7,4), ('eq-sfp27-20',27,20,7,4), ('eq-sfp20-27',20,27,7,4)):
        out['pairs'][name] = pr.pair_bench(name, si, di, duration=dur, sample_s=ss, bidir=False)
        s = out['pairs'][name].get('sample') or {}
        print('PAIR', name, 'sample_cpu', s.get('cpu_delta'), 'irq', out['pairs'][name].get('board_irq_delta_total'),
              'hostdelta', (out['pairs'][name].get('host_stats_delta') or {}), flush=True)
        save('eq-pairs-result', json.dumps(out['pairs'], indent=2))
    out['counts2'] = storm_counts('eq-aftertraffic')
    out['hygiene'] = pr.dmesg_hygiene('eqhyg')
    out['dmesg'] = sh("dmesg | grep -Ei 'p225 loaded|dp3b loaded|lan_only|sfp_arl|sfp_bridge|bridge sync|bridge hash|nonmember|bridge_fdb|skip' | tail -80", 25, 'eq-dmesg')
    out['arl'] = sh('cat ' + DBG + '/arl_dump', 25, 'eq-arl-last')
    save(args.prefix + '-eq-result', json.dumps(out, indent=2))
    print('COUNTS', out['counts0']['counts'], out['counts1']['counts'], out['counts2']['counts'], flush=True)
    print('SFP_SETUP', {k: out['bootcheck']['sfp_setup'].get(k) for k in ('ok','members','iso','lan_only','carrier')}, flush=True)
    print('HYGIENE', out['hygiene'], flush=True)
    return out

def do_finish(args):
    P(args.prefix)
    out = {}
    out['postcheck'] = pr.postcheck('postcheck')
    out['hygiene'] = pr.dmesg_hygiene('posthyg')
    try:
        ha = pr.ha_off('haoff')
        out['ha'] = {k: ha.get(k) for k in ('V', 'W', 'mA', 'ping_ok')}
    except Exception as e:
        out['ha_err'] = str(e)
    save(args.prefix + '-finish-result', json.dumps({k: v for k, v in out.items() if k != 'postcheck'}, indent=2))
    print('POSTCHECK_DONE; HA', out.get('ha'), 'HYGIENE', out['hygiene'], flush=True)
    return out

def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest='cmd', required=True)
    for name in ('prep', 'boot', 'bootcheck', 'sfp-ab', 'storm', 'aging', 'eq', 'finish'):
        p = sub.add_parser(name)
        if name == 'prep':
            pass
        if name == 'boot':
            p.add_argument('--tag', required=True); p.add_argument('--elf', required=True); p.add_argument('--dtb', required=True); p.add_argument('--prefix', required=True)
        if name in ('bootcheck', 'sfp-ab', 'storm', 'aging', 'eq', 'finish'):
            p.add_argument('--prefix', required=True)
        if name == 'aging':
            p.add_argument('--timeout', type=int, default=420)
    args = ap.parse_args()
    if args.cmd == 'prep': do_prep(args)
    elif args.cmd == 'boot': do_boot(args)
    elif args.cmd == 'bootcheck': do_bootcheck(args)
    elif args.cmd == 'sfp-ab': do_sfp_ab(args)
    elif args.cmd == 'storm': do_storm(args)
    elif args.cmd == 'aging': do_aging(args)
    elif args.cmd == 'eq': do_eq(args)
    elif args.cmd == 'finish': do_finish(args)

if __name__ == '__main__':
    main()
