#!/usr/bin/env python3
"""p224 C1 supplementary evidence harness.

Tasks:
  1) p224l 300s ARL aging clean retest (fresh spoofed if27 SA -> silent wait -> relearn -> LAN HW check).
  2) p224 default strict-mode SFP failure r58 evidence (m2_reason/m2_fc/m1_vport/m1_bridge + SFP counters).

Logs: port/owrt-test/logs/p224l-aging-* and p224-default-r58-*.
"""
import argparse, importlib.util, json, os, re, subprocess, sys, time

ARGV = list(sys.argv)
BASE = '/home/enthlinn/BGW320/port/owrt-test/p224_round.py'
spec = importlib.util.spec_from_file_location('p224r', BASE)
pr = importlib.util.module_from_spec(spec)
sys.argv = ['p224supp', 'x']
spec.loader.exec_module(pr)
sys.argv = ARGV

PS = pr.PS
UDP_PS = r'C:\temp\m8-e3\p222_udp.ps1'
SPOOF_PS = r'C:\temp\m8-e3\p224_spoof27.ps1'
LOGDIR = pr.LOGDIR
DBG = pr.DBG
P125 = pr.P125
TFT = pr.TFT
CUR_PREFIX = 'p224l-aging'
SPOOF_MAC_HEX = '021122334455'
SPOOF_MAC_COL = '02:11:22:33:44:55'
SPOOF_MAC_DASH = '02-11-22-33-44-55'
ORIG_MAC_HEX = '001631F0798D'
ORIG_MAC_DASH = '00-16-31-F0-79-8D'

def set_prefix(p):
    global CUR_PREFIX
    CUR_PREFIX = p
    def lp(name):
        name = re.sub(r'^(p220|p222|p224)-', '', name)
        if not name.startswith(CUR_PREFIX + '-'):
            name = CUR_PREFIX + '-' + name
        if not name.endswith(('.txt', '.json')):
            name += '.txt'
        return os.path.join(LOGDIR, name)
    pr.logpath = lp
    pr.p220.logpath = lp

def save(name, text):
    pr.save(name, text)

def clean(text):
    return '\n'.join(pr.p220.clean(text or ''))

def cmd(name, c, timeout=35, show=600):
    t = pr.sh(c, timeout, name)
    print('CMD[%s] len=%d' % (name, len(t or '')), flush=True)
    if show:
        c2 = clean(t)
        if len(c2) > show:
            c2 = c2[:show] + ' ...[trunc]'
        print(c2, flush=True)
    return t

def wait_shell(timeout=90):
    t0 = time.time()
    while time.time() - t0 < timeout:
        try:
            tail = open('/mnt/c/temp/serial.log', 'rb').read()[-8000:]
        except Exception:
            tail = b''
        if b'root@ImmortalWrt' in tail:
            try:
                pr.p220.send_chunk(b'\r')
            except Exception:
                pass
            time.sleep(0.5)
            return True
        try:
            pr.p220.send_chunk(b'\r')
        except Exception:
            pass
        time.sleep(1.0)
    return False

def cp_scripts():
    os.makedirs('/mnt/c/temp/m8-e3', exist_ok=True)
    for n in ('p222_udp.ps1', 'p222_move.ps1', 'p224_spoof27.ps1'):
        src = os.path.join('/home/enthlinn/BGW320/port/owrt-test', n)
        dst = os.path.join('/mnt/c/temp/m8-e3', n)
        if os.path.exists(src):
            import shutil
            shutil.copyfile(src, dst)
        print('script', n, os.path.exists(dst), flush=True)

def do_prep(prefix):
    set_prefix(prefix)
    cp_scripts()
    out = {}
    for tag, elf, dtb in (('p224l-aging', 'k618p224l.elf', 'k618p224l.dtb'),
                          ('p224-default-r58', 'k618p224.elf', 'k618p224.dtb')):
        rec = {}
        for label, fn in (('elf', elf), ('dtb', dtb)):
            p = os.path.join(TFT, fn)
            rec[label] = {'path': p, 'exists': os.path.exists(p)}
            if os.path.exists(p):
                import hashlib
                rec[label]['md5'] = hashlib.md5(open(p, 'rb').read()).hexdigest()
        out[tag] = rec
    save('prep-artifacts', json.dumps(out, indent=2))
    ha = subprocess.run(['python3', pr.HAP, 'status'], capture_output=True, text=True)
    save('prep-ha-status', ha.stdout + ha.stderr)
    print(ha.stdout, flush=True)
    hb = pr.host_baseline('prep-host-baseline')
    print(hb[:1200], flush=True)
    print(json.dumps(out, indent=2), flush=True)
    return out

def do_boot(tag, elf, dtb, prefix):
    set_prefix(prefix)
    cp_scripts()
    env = dict(os.environ, TAG=tag, ELF=elf, DTB=dtb, IFINDEX='20', SET_PORT='1')
    r = subprocess.run(['python3', P125], env=env, capture_output=True, text=True, timeout=700)
    txt = (r.stdout or '') + (r.stderr or '')
    save('boot-run', txt)
    print('BOOT rc=%s tail=%s' % (r.returncode, txt[-800:]), flush=True)
    ok = wait_shell(60)
    print('WAIT_SHELL', ok, flush=True)
    t = pr.sh('uname -r; cat /proc/cmdline; uptime', 40, 'boot-id')
    print('BOOT_ID', clean(t), flush=True)
    return r.returncode, ok, clean(t)

def ps_run(name, args, timeout=120):
    out, rc = pr.ps_file(SPOOF_PS, args, timeout=timeout, tag=name)
    print('PS[%s] rc=%s: %s' % (name, rc, out.strip()[-800:]), flush=True)
    return out, rc

def ipv6_state():
    out = pr.ps_cmd("$n=(Get-NetAdapter -InterfaceIndex 27).Name; (Get-NetAdapterBinding -Name $n -ComponentID ms_tcpip6).Enabled", 20).strip()
    return out

def ipv6_set(enable):
    state = 'true' if enable else 'false'
    # Direct PowerShell: Enable-/Disable-NetAdapterBinding
    cmdlet = 'Enable-NetAdapterBinding' if enable else 'Disable-NetAdapterBinding'
    out = pr.ps_cmd("$n=(Get-NetAdapter -InterfaceIndex 27).Name; %s -Name $n -ComponentID ms_tcpip6 -Confirm:$false -ErrorAction Stop; (Get-NetAdapterBinding -Name $n -ComponentID ms_tcpip6).Enabled" % cmdlet, 30)
    print('IPV6_SET %s -> %s' % (enable, out.strip()), flush=True)
    return out

def board_arl(name, tag=''):
    t = pr.sh('cat ' + DBG + '/arl_dump 2>&1', 30, name)
    p = pr.parse_arl(t)
    return t, p

def m2reason_parse(raw):
    d = {}
    for m in re.finditer(r'm2_reason\[(\d+)\]=([0-9]+)', raw or ''):
        d[m.group(1)] = int(m.group(2))
    full = re.search(r'm2_reason full=([0-9]+)', raw or '')
    return d, (int(full.group(1)) if full else None)

def m2reason_read(name):
    t = pr.sh("dd if=" + DBG + "/m2_fc bs=32768 count=1 2>/dev/null | grep -E 'm2_reason full|m2_reason\\['", 30, name)
    d, full = m2reason_parse(t)
    print('M2REASON[%s] full=%s r2=%s r16=%s r17=%s r41=%s r58=%s' % (name, full, d.get('2'), d.get('16'), d.get('17'), d.get('41'), d.get('58')), flush=True)
    return {'full': full, 'counts': d, 'raw': t}

def board_dev(name):
    t = pr.sh("grep -E 'm3lan0|m3lan1|m3lan4|m3sfp0|br-lan' /proc/net/dev", 20, name)
    return {'raw': t, 'parsed': pr.netdev_parse(t)}

def board_irq(name):
    t = pr.sh("grep -E '^ *(36|39|40|52|53|54):' /proc/interrupts", 20, name)
    return {'raw': t, 'parsed': pr.irq_parse(t)}

def read_full_m2fc(name):
    return pr.sh("dd if=" + DBG + "/m2_fc bs=32768 count=1 2>/dev/null", 35, name)

def read_m1vport(name):
    return pr.sh('cat ' + DBG + '/m1_vport 2>&1', 30, name)

def read_m1bridge(name):
    return pr.sh('cat ' + DBG + '/m1_bridge 2>&1', 30, name)

def read_dbg_list(name):
    return pr.sh('ls ' + DBG + ' 2>&1', 20, name)

def read_arl_text(name):
    return pr.sh('cat ' + DBG + '/arl_dump 2>&1', 30, name)

def wait_brport_fwd(ifn='m3sfp0', timeout=40):
    t0 = time.time(); last = None
    while time.time() - t0 < timeout:
        t = pr.sh('cat /sys/class/net/%s/brport/state 2>&1' % ifn, 10, 'brstate')
        vals = [int(x) for x in re.findall(r'(?m)^\s*(\d+)\s*$', t or '')]
        last = vals[-1] if vals else None
        if last == 3:
            return True, round(time.time() - t0, 1), last
        time.sleep(2)
    return False, round(time.time() - t0, 1), last

def ensure_m3sfp(prefix_name):
    out = {}
    out['up'] = pr.sh('ip link set m3sfp0 up 2>&1; sleep 3; cat /sys/class/net/m3sfp0/carrier 2>&1; cat /sys/class/net/m3sfp0/operstate 2>&1', 30, prefix_name + '-up')
    out['master0'] = pr.sh('readlink /sys/class/net/m3sfp0/master 2>&1', 10, prefix_name + '-master0').strip()
    if 'br-lan' not in out['master0']:
        out['addif'] = pr.sh('brctl addif br-lan m3sfp0 2>&1; sleep 1; readlink /sys/class/net/m3sfp0/master 2>&1', 25, prefix_name + '-addif')
    out['master'] = pr.sh('readlink /sys/class/net/m3sfp0/master 2>&1', 10, prefix_name + '-master').strip()
    out['fwd_ok'], out['fwd_wait'], out['brport_state'] = wait_brport_fwd('m3sfp0', 40)
    out['carrier'] = pr.sh('cat /sys/class/net/m3sfp0/carrier 2>&1', 10, prefix_name + '-carrier2').strip()
    out['br'] = pr.sh('brctl show 2>&1', 20, prefix_name + '-br').strip()
    print('SFP_ENSURE carrier=%r master=%r fwd=%s wait=%s brport=%r' % (out['carrier'], out['master'], out['fwd_ok'], out['fwd_wait'], out['brport_state']), flush=True)
    return out

def load_host_php():
    pass

def aging_base():
    set_prefix('p224l-aging')
    out = {}
    t = pr.sh('uname -r; cat /proc/cmdline; uptime', 35, 'boot-id'); out['id'] = t
    out['overlay'] = pr.sh('grep xrdp_m3_probe /etc/modules.d/60-xrdp-m3', 20, 'boot-overlay')
    out['loaded'] = pr.sh("dmesg | grep -Ei 'm3-.*loaded|p224.*loaded|xrdp_m3.*loaded' | tail -5", 20, 'boot-loaded')
    out['dbgl'] = read_dbg_list('boot-dbglist')
    out['m2fc'] = read_full_m2fc('boot-m2fc-full')
    out['m2reason'] = m2reason_read('boot-m2reason')
    out['m1vport'] = read_m1vport('boot-m1vport')
    out['m1bridge'] = read_m1bridge('boot-m1bridge')
    out['arl0'] = read_arl_text('boot-arl')
    out['dev0'] = board_dev('boot-dev')
    out['irq0'] = board_irq('boot-irq')
    out['sfp'] = ensure_m3sfp('sfp')
    # check host if27 status before spoof
    out['host_pre'] = pr.ps_cmd("Get-NetAdapter -InterfaceIndex 27 | Select-Object Status,MacAddress,LinkSpeed | Format-List; Get-NetIPAddress -InterfaceIndex 27 -AddressFamily IPv4 | Select-Object IPAddress,AddressState | Format-Table -Auto", 30)
    save('host-pre', out['host_pre'])
    print('HOST_PRE', out['host_pre'][-400:], flush=True)
    # disable IPv6 on if27 during test to prevent RS/MLD refreshing the test SA
    out['ipv6_before'] = ipv6_state()
    print('IPV6_BEFORE', repr(out['ipv6_before']), flush=True)
    if out['ipv6_before'].strip().lower() == 'true':
        out['ipv6_disable'] = ipv6_set(False)
        out['ipv6_disabled'] = True
    else:
        out['ipv6_disabled'] = False
    # set spoof MAC
    psout, rc = ps_run('spoof-set', ['-Action', 'set', '-IfIndex', '27', '-Key', '0019', '-SpoofHex', SPOOF_MAC_HEX, '-OriginalHex', ORIG_MAC_HEX])
    out['spoof_set_out'] = psout; out['spoof_set_rc'] = rc
    # Wait for host link and board SFP brport forwarding again after host restart
    out['fwd_ok2'], out['fwd_wait2'], out['brport_state2'] = wait_brport_fwd('m3sfp0', 40)
    out['carrier2'] = pr.sh('cat /sys/class/net/m3sfp0/carrier 2>&1', 10, 'spoof-carrier').strip()
    out['host_after_spoof'] = pr.ps_cmd("Get-NetAdapter -InterfaceIndex 27 | Select-Object Status,MacAddress,LinkSpeed | Format-List; Get-NetIPAddress -InterfaceIndex 27 -AddressFamily IPv4 | Select-Object IPAddress,AddressState | Format-Table -Auto", 30)
    save('host-after-spoof', out['host_after_spoof'])
    print('HOST_AFTER_SPOOF', out['host_after_spoof'][-400:], flush=True)
    out['arl_after_spoof'] = read_arl_text('spoof-arl')
    out['m2fc_after_spoof'] = read_full_m2fc('spoof-m2fc-full')
    save('base-summary', json.dumps({k: v for k, v in out.items() if not isinstance(v, str) or len(v) < 2000}, indent=2))
    print('AGING_BASE_DONE', flush=True)
    return out

def aging_learn():
    set_prefix('p224l-aging')
    out = {}
    t0, p0 = board_arl('learn-pre-arl')
    out['arl_pre'] = pr.compact_arl(p0)
    print('ARL_PRE target=%s entries=%s' % (SPOOF_MAC_COL in p0.get('entries', {}), sorted(p0.get('entries', {}).keys())), flush=True)
    res = pr.run_udp('learn-unknown-27', 27, '192.168.1.101', 20, '02-00-00-00-00-99', '192.168.1.231', packets=2, interval_ms=150, payload=64, timeout=60)
    out['send'] = {'rc': res['rc'], 'send': res['send'], 'stats': res['stats']}
    time.sleep(1.5)
    t1, p1 = board_arl('learn-post-arl')
    out['arl_post'] = pr.compact_arl(p1)
    out['target_in_arl'] = SPOOF_MAC_COL in p1.get('entries', {})
    out['target_entry'] = p1.get('entries', {}).get(SPOOF_MAC_COL)
    print('ARL_POST target=%s entry=%s entries=%s' % (out['target_in_arl'], out['target_entry'], sorted(p1.get('entries', {}).keys())), flush=True)
    # fallback: send 2 frames to known if20 MAC from if27 if unknown DA did not learn
    if not out['target_in_arl']:
        res2 = pr.run_udp('learn-known-27', 27, '192.168.1.101', 20, '00-E0-1A-5C-24-A6', '192.168.1.232', packets=2, interval_ms=150, payload=64, timeout=60)
        out['send_fallback'] = {'rc': res2['rc'], 'send': res2['send'], 'stats': res2['stats']}
        time.sleep(1.5)
        t2, p2 = board_arl('learn-fallback-arl')
        out['arl_fallback'] = pr.compact_arl(p2)
        out['target_in_arl_fallback'] = SPOOF_MAC_COL in p2.get('entries', {})
        out['target_entry_fallback'] = p2.get('entries', {}).get(SPOOF_MAC_COL)
        print('ARL_FALLBACK target=%s entry=%s entries=%s' % (out['target_in_arl_fallback'], out['target_entry_fallback'], sorted(p2.get('entries', {}).keys())), flush=True)
    out['dmesg'] = pr.sh("dmesg | grep -Ei 'arl_learn|arl_age|bridge_fdb|moved|learn' | tail -40", 20, 'learn-dmesg')
    save('learn-summary', json.dumps(out, indent=2))
    print('AGING_LEARN_DONE', flush=True)
    return out

def aging_wait(max_s=420, interval=20, min_silent=310):
    set_prefix('p224l-aging')
    res = {'start': time.time(), 'snapshots': [], 'target_mac': SPOOF_MAC_COL, 'interval': interval, 'max_s': max_s, 'min_silent': min_silent}
    # host tx stats before/after silent period (local reads only)
    try:
        hs0 = pr.adapter_stats(27)
    except Exception as e:
        hs0 = {'err': str(e)}
    res['host27_stats_start'] = hs0
    t0 = time.time(); removed_at = None; last = None
    # initial snapshot
    t, p = board_arl('wait-arl-000')
    res['arl0'] = pr.compact_arl(p)
    ent0 = p.get('entries', {})
    res['target_in_arl_start'] = SPOOF_MAC_COL in ent0
    res['age0'] = {k: p.get(k) for k in ('age_ticks', 'age_kept', 'age_removed', 'age_errors', 'arl_age_sec')}
    print('WAIT_START target_in_arl=%s age0=%s entries=%s' % (res['target_in_arl_start'], res['age0'], sorted(ent0.keys())), flush=True)
    while True:
        el = round(time.time() - t0, 1)
        if el > max_s:
            break
        time.sleep(interval)
        el = round(time.time() - t0, 1)
        t, p = board_arl('wait-arl-%03d' % int(el))
        ent = p.get('entries', {})
        snap = {'t': el, 'target_in_arl': SPOOF_MAC_COL in ent,
                'entries': sorted(ent.keys()),
                'age': {k: p.get(k) for k in ('age_ticks', 'age_kept', 'age_removed', 'age_errors', 'arl_age_sec')},
                'target_entry': ent.get(SPOOF_MAC_COL)}
        res['snapshots'].append(snap); last = snap
        print('WAIT t=%ss target=%s removed=%s kept=%s entries_n=%d' % (el, snap['target_in_arl'], snap['age'].get('age_removed'), snap['age'].get('age_kept'), len(ent)), flush=True)
        if not snap['target_in_arl'] and removed_at is None:
            removed_at = el; res['removed_at'] = el
        # require observed removal and >= min_silent secs total
        if removed_at is not None and el >= min_silent:
            break
    res['end'] = time.time(); res['elapsed'] = round(res['end'] - t0, 1)
    res['removed_seen'] = removed_at is not None
    res['last'] = last
    res['arl_last'] = pr.compact_arl(pr.parse_arl(read_arl_text('wait-arl-last')))
    try:
        hs1 = pr.adapter_stats(27)
    except Exception as e:
        hs1 = {'err': str(e)}
    res['host27_stats_end'] = hs1
    if isinstance(hs0, dict) and isinstance(hs1, dict) and 'txP' in hs0 and 'txP' in hs1:
        res['host27_txP_delta'] = hs1['txP'] - hs0['txP']
        res['host27_txUni_delta'] = hs1.get('txUni', 0) - hs0.get('txUni', 0)
    save('wait-summary', json.dumps(res, indent=2))
    print('WAIT_DONE removed_seen=%s removed_at=%s elapsed=%s host_txP_delta=%s' % (res['removed_seen'], res.get('removed_at'), res['elapsed'], res.get('host27_txP_delta')), flush=True)
    return res

def aging_relearn():
    set_prefix('p224l-aging')
    out = {}
    t0, p0 = board_arl('relearn-pre-arl')
    out['arl_pre'] = pr.compact_arl(p0)
    out['target_before'] = SPOOF_MAC_COL in p0.get('entries', {})
    print('RELEARN_PRE target=%s entries=%s' % (out['target_before'], sorted(p0.get('entries', {}).keys())), flush=True)
    res = pr.run_udp('relearn-known-27', 27, '192.168.1.101', 20, '00-E0-1A-5C-24-A6', '192.168.1.232', packets=2, interval_ms=150, payload=64, timeout=60)
    out['send'] = {'rc': res['rc'], 'send': res['send'], 'stats': res['stats']}
    time.sleep(1.5)
    t1, p1 = board_arl('relearn-post-arl')
    out['arl_post'] = pr.compact_arl(p1)
    out['target_after'] = SPOOF_MAC_COL in p1.get('entries', {})
    out['target_entry'] = p1.get('entries', {}).get(SPOOF_MAC_COL)
    print('RELEARN_POST target=%s entry=%s entries=%s' % (out['target_after'], out['target_entry'], sorted(p1.get('entries', {}).keys())), flush=True)
    out['dmesg_relearn'] = pr.sh("dmesg | grep -Ei 'arl_learn|arl_age|moved|learned|bridge_fdb' | tail -30", 20, 'relearn-dmesg')
    # short LAN hardware direct pair if14->if20 (8s, sample 5s)
    try:
        pair = pr.pair_bench('aging-lanpair', 14, 20, duration=8, sample_s=5, bidir=False)
        out['lanpair'] = pair
        print('LANPAIR sample=%s dev=%s irq=%s hostdelta=%s' % (pair.get('sample'), pair.get('board_dev_delta_total'), pair.get('board_irq_delta_total'), pair.get('host_stats_delta')), flush=True)
    except Exception as e:
        out['lanpair_err'] = str(e)
        print('LANPAIR_ERR', e, flush=True)
    # confirm target still in ARL after LAN pair
    t2, p2 = board_arl('relearn-lanpair-arl')
    out['arl_after_lanpair'] = pr.compact_arl(p2)
    out['target_after_lanpair'] = SPOOF_MAC_COL in p2.get('entries', {})
    save('relearn-summary', json.dumps(out, indent=2))
    print('AGING_RELEARN_DONE', flush=True)
    return out

def aging_finish():
    set_prefix('p224l-aging')
    out = {}
    # restore original MAC
    psout, rc = ps_run('spoof-restore', ['-Action', 'restore', '-IfIndex', '27', '-Key', '0019', '-SpoofHex', SPOOF_MAC_HEX, '-OriginalHex', ORIG_MAC_HEX])
    out['spoof_restore_out'] = psout; out['spoof_restore_rc'] = rc
    out['host_after_restore'] = pr.ps_cmd("Get-NetAdapter -InterfaceIndex 27 | Select-Object Status,MacAddress,LinkSpeed | Format-List; Get-NetIPAddress -InterfaceIndex 27 -AddressFamily IPv4 | Select-Object IPAddress,AddressState | Format-Table -Auto", 30)
    save('host-after-restore', out['host_after_restore'])
    print('HOST_AFTER_RESTORE', out['host_after_restore'][-500:], flush=True)
    # re-enable IPv6 if we disabled it
    out['ipv6_now'] = ipv6_state()
    print('IPV6_NOW', repr(out['ipv6_now']), flush=True)
    if out['ipv6_now'].strip().lower() != 'true':
        out['ipv6_enable_out'] = ipv6_set(True)
    # check state summary files for ipv6_disabled
    try:
        bs = json.load(open(os.path.join(LOGDIR, 'p224l-aging-base-summary.txt')))
        if bs.get('ipv6_disabled'):
            if ipv6_state().strip().lower() != 'true':
                out['ipv6_enable_out2'] = ipv6_set(True)
    except Exception as e:
        out['ipv6_check_err'] = str(e)
    out['host_final'] = pr.host_baseline('host-final-baseline')
    # board final states
    out['id'] = pr.sh('uname -r; cat /proc/cmdline; uptime', 35, 'final-id')
    out['arl'] = read_arl_text('final-arl')
    out['m2reason'] = m2reason_read('final-m2reason')
    out['m1vport'] = read_m1vport('final-m1vport')
    out['m1bridge'] = read_m1bridge('final-m1bridge')
    out['m2fc'] = read_full_m2fc('final-m2fc-full')
    out['irq'] = board_irq('final-irq')
    out['dev'] = board_dev('final-dev')
    out['sfp_carrier'] = pr.sh('cat /sys/class/net/m3sfp0/carrier 2>&1', 10, 'final-sfp-carrier').strip()
    out['oops'] = pr.sh("dmesg | grep -Ei 'Oops|BUG:|Kernel panic' | tail -20; echo ===COUNT; dmesg | grep -Ec 'Oops|BUG:' || true", 25, 'final-oops')
    out['mmc'] = pr.sh("grep -i mmc /proc/mounts; grep -i mmcblk /proc/cmdline; echo ===DEV; ls /dev/mmcblk* 2>&1 | head", 20, 'final-mmc')
    out['dmesg_tail'] = pr.sh('dmesg | tail -30', 20, 'final-dmesg-tail')
    # postcheck reuse (will save prefix files)
    try:
        out['postcheck'] = pr.postcheck('postcheck')
    except Exception as e:
        out['postcheck_err'] = str(e)
    # HA off
    try:
        ha = pr.ha_off('haoff')
        out['ha'] = {k: ha.get(k) for k in ('V', 'W', 'mA', 'ping_ok')}
        print('HA', out['ha'], flush=True)
    except Exception as e:
        out['ha_err'] = str(e)
    save('finish-summary', json.dumps({k: v for k, v in out.items() if k not in ('postcheck', 'host_final')}, indent=2))
    print('AGING_FINISH_DONE', flush=True)
    return out

def r58_base():
    set_prefix('p224-default-r58')
    out = {}
    out['id'] = pr.sh('uname -r; cat /proc/cmdline; uptime', 35, 'boot-id')
    out['overlay'] = pr.sh('grep xrdp_m3_probe /etc/modules.d/60-xrdp-m3', 20, 'boot-overlay')
    out['loaded'] = pr.sh("dmesg | grep -Ei 'm3-.*loaded|p224.*loaded|xrdp_m3.*loaded|lan_only|sfp_arl|sfp_bridge|bridge hash' | tail -40", 25, 'boot-loaded')
    out['dbgl'] = read_dbg_list('boot-dbglist')
    out['params'] = pr.sh("for f in /sys/module/xrdp_m3_probe/parameters/*; do echo $f=$(cat $f 2>/dev/null); done", 25, 'boot-params')
    out['arl0'] = read_arl_text('base-arl')
    out['m2fc0'] = read_full_m2fc('base-m2fc-full')
    out['m2reason0'] = m2reason_read('base-m2reason')
    out['m1vport0'] = read_m1vport('base-m1vport')
    out['m1bridge0'] = read_m1bridge('base-m1bridge')
    out['dev0'] = board_dev('base-dev')
    out['irq0'] = board_irq('base-irq')
    out['sfp'] = ensure_m3sfp('sfp')
    out['host_pre'] = pr.ps_cmd("Get-NetAdapter -InterfaceIndex 20,27 | Select-Object InterfaceIndex,Status,MacAddress,LinkSpeed | Format-Table -Auto; Get-NetIPAddress -InterfaceIndex 20,27 -AddressFamily IPv4 | Select-Object InterfaceIndex,IPAddress,AddressState | Format-Table -Auto", 30)
    save('host-pre', out['host_pre'])
    print('HOST_PRE', out['host_pre'][-500:], flush=True)
    out['stats20_before'] = pr.adapter_stats(20)
    out['stats27_before'] = pr.adapter_stats(27)
    out['m1vport_after_sfp'] = read_m1vport('base-m1vport-postsfp')
    out['m1bridge_after_sfp'] = read_m1bridge('base-m1bridge-postsfp')
    out['m2reason_after_sfp'] = m2reason_read('base-m2reason-postsfp')
    out['arl_after_sfp'] = read_arl_text('base-arl-postsfp')
    out['dev_after_sfp'] = board_dev('base-dev-postsfp')
    save('base-summary', json.dumps({k: v for k, v in out.items() if isinstance(v, (dict, list, int, float, bool)) or (isinstance(v, str) and len(v) < 2000)}, indent=2))
    print('R58_BASE_DONE', flush=True)
    return out

def r58_test():
    set_prefix('p224-default-r58')
    out = {}
    # snapshots before any test frames
    out['arl_before'] = read_arl_text('test-arl-before')
    out['m2reason_before'] = m2reason_read('test-m2reason-before')
    out['m2fc_before'] = read_full_m2fc('test-m2fc-before')
    out['m1vport_before'] = read_m1vport('test-m1vport-before')
    out['m1bridge_before'] = read_m1bridge('test-m1bridge-before')
    out['dev_before'] = board_dev('test-dev-before')
    out['stats20_before'] = pr.adapter_stats(20)
    out['stats27_before'] = pr.adapter_stats(27)
    # Direction A: if27 -> if20 (10 UDP frames, known dst if20 MAC)
    resA = pr.run_udp('r58-27to20', 27, '192.168.1.101', 20, '00-E0-1A-5C-24-A6', '192.168.1.233', packets=10, interval_ms=100, payload=64, timeout=60)
    out['send_27to20'] = {'rc': resA['rc'], 'send': resA['send'], 'stats': resA['stats']}
    time.sleep(1.2)
    out['m2reason_after27to20'] = m2reason_read('test-m2reason-after27to20')
    out['dev_after27to20'] = board_dev('test-dev-after27to20')
    out['stats20_after27to20'] = pr.adapter_stats(20)
    out['stats27_after27to20'] = pr.adapter_stats(27)
    out['m1vport_after27to20'] = read_m1vport('test-m1vport-after27to20')
    out['m1bridge_after27to20'] = read_m1bridge('test-m1bridge-after27to20')
    out['m2fc_after27to20'] = read_full_m2fc('test-m2fc-after27to20')
    out['arl_after27to20'] = read_arl_text('test-arl-after27to20')
    # Direction B: if20 -> if27 (10 UDP frames, known dst if27 MAC)
    resB = pr.run_udp('r58-20to27', 20, '192.168.1.100', 27, ORIG_MAC_DASH, '192.168.1.101', packets=10, interval_ms=100, payload=64, timeout=60)
    out['send_20to27'] = {'rc': resB['rc'], 'send': resB['send'], 'stats': resB['stats']}
    time.sleep(1.2)
    out['m2reason_after20to27'] = m2reason_read('test-m2reason-after20to27')
    out['dev_after20to27'] = board_dev('test-dev-after20to27')
    out['stats20_after20to27'] = pr.adapter_stats(20)
    out['stats27_after20to27'] = pr.adapter_stats(27)
    out['m1vport_after20to27'] = read_m1vport('test-m1vport-after20to27')
    out['m1bridge_after20to27'] = read_m1bridge('test-m1bridge-after20to27')
    out['m2fc_after20to27'] = read_full_m2fc('test-m2fc-after20to27')
    out['arl_after20to27'] = read_arl_text('test-arl-after20to27')
    out['dmesg_sfp'] = pr.sh("dmesg | grep -Ei 'vport_cfg|sfp_arl|lan_only|bridge hash|skip.*nonmember|fdb' | tail -80", 25, 'test-dmesg-sfp')
    out['dmesg_reason'] = pr.sh("dmesg | grep -Ei 'r58|reason|m2_reason' | tail -40", 20, 'test-dmesg-reason')
    # compute concise r58 deltas
    def g(x, k):
        return (x.get('counts') or {}).get(k)
    b = out['m2reason_before']; a1 = out['m2reason_after27to20']; a2 = out['m2reason_after20to27']
    out['r58_delta'] = {
        'before': g(b, '58'), 'after27to20': g(a1, '58'), 'after20to27': g(a2, '58'),
        'd27to20': (g(a1, '58') - g(b, '58')) if (g(a1, '58') is not None and g(b, '58') is not None) else None,
        'd20to27': (g(a2, '58') - g(a1, '58')) if (g(a2, '58') is not None and g(a1, '58') is not None) else None,
        'full_before': b.get('full'), 'full_after27': a1.get('full'), 'full_after20': a2.get('full'),
    }
    print('R58_DELTA', out['r58_delta'], flush=True)
    save('test-summary', json.dumps({k: (v if not isinstance(v, str) or len(v) < 3000 else v[:3000]) for k, v in out.items()}, indent=2))
    print('R58_TEST_DONE', flush=True)
    return out

def r58_finish():
    set_prefix('p224-default-r58')
    out = {}
    out['id'] = pr.sh('uname -r; cat /proc/cmdline; uptime', 35, 'final-id')
    out['arl'] = read_arl_text('final-arl')
    out['m2reason'] = m2reason_read('final-m2reason')
    out['m1vport'] = read_m1vport('final-m1vport')
    out['m1bridge'] = read_m1bridge('final-m1bridge')
    out['m2fc'] = read_full_m2fc('final-m2fc-full')
    out['irq'] = board_irq('final-irq')
    out['dev'] = board_dev('final-dev')
    out['oops'] = pr.sh("dmesg | grep -Ei 'Oops|BUG:|Kernel panic' | tail -20; echo ===COUNT; dmesg | grep -Ec 'Oops|BUG:' || true", 25, 'final-oops')
    out['mmc'] = pr.sh("grep -i mmc /proc/mounts; grep -i mmcblk /proc/cmdline; echo ===DEV; ls /dev/mmcblk* 2>&1 | head", 20, 'final-mmc')
    out['dmesg_tail'] = pr.sh('dmesg | tail -30', 20, 'final-dmesg-tail')
    try:
        out['postcheck'] = pr.postcheck('postcheck')
    except Exception as e:
        out['postcheck_err'] = str(e)
    try:
        ha = pr.ha_off('haoff')
        out['ha'] = {k: ha.get(k) for k in ('V', 'W', 'mA', 'ping_ok')}
        print('HA', out['ha'], flush=True)
    except Exception as e:
        out['ha_err'] = str(e)
    save('finish-summary', json.dumps({k: v for k, v in out.items() if k != 'postcheck'}, indent=2))
    print('R58_FINISH_DONE', flush=True)
    return out

def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest='mode', required=True)
    p = sub.add_parser('prep'); p.add_argument('--prefix', default='p224l-aging')
    p = sub.add_parser('boot'); p.add_argument('--tag', required=True); p.add_argument('--elf', required=True); p.add_argument('--dtb', required=True); p.add_argument('--prefix', required=True)
    for m in ('aging-base', 'aging-learn', 'aging-wait', 'aging-relearn', 'aging-finish',
              'r58-base', 'r58-test', 'r58-finish'):
        sub.add_parser(m)
    a = ap.parse_args()
    if a.mode == 'prep': do_prep(a.prefix)
    elif a.mode == 'boot': do_boot(a.tag, a.elf, a.dtb, a.prefix)
    elif a.mode == 'aging-base': aging_base()
    elif a.mode == 'aging-learn': aging_learn()
    elif a.mode == 'aging-wait': aging_wait()
    elif a.mode == 'aging-relearn': aging_relearn()
    elif a.mode == 'aging-finish': aging_finish()
    elif a.mode == 'r58-base': r58_base()
    elif a.mode == 'r58-test': r58_test()
    elif a.mode == 'r58-finish': r58_finish()

if __name__ == '__main__':
    main()
