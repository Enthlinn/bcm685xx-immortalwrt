#!/usr/bin/env python3
"""p224 board test harness (route C: L2 ARL hardware forwarding; p224/p224s/fallback).

Modes:
  preflight                         host/artifact check only (no board access)
  boot --tag p222 --elf ... --dtb ...   cold boot via p125_boot.py
  run --tag p224 --phase default    functional/performance/sync/aging tests
  run --tag p224s --phase sfp       SFP focus after boot
  run --tag p222b --phase fallback  fallback (arl_learn=0) comparison
  ha-off --tag p224                 guarded HA off + W/mA/V + board ping
  postcheck --tag p224              final board postcheck

Board is assumed already booted for 'run'; serial is via /mnt/c/temp/serial.log.
Only uses existing scripts p222_udp.ps1 / p222_move.ps1 / p125_boot.py / hap.py.
"""
import argparse, importlib.util, json, os, re, shutil, subprocess, sys, time

_ARGV = list(sys.argv)
BASE = '/home/enthlinn/BGW320/port/owrt-test/p220_variant.py'
spec = importlib.util.spec_from_file_location('p220v', BASE)
p220 = importlib.util.module_from_spec(spec)
sys.argv = ['p222', 'f']
spec.loader.exec_module(p220)
sys.argv = _ARGV
p220.PREFIX = 'p224'

LOGDIR = '/home/enthlinn/BGW320/port/owrt-test/logs'
TFT = '/mnt/c/tftproot'
PS = '/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe'
UDP_PS = r'C:\temp\m8-e3\p222_udp.ps1'
MOVE_PS = r'C:\temp\m8-e3\p222_move.ps1'
HAP = '/home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py'
P125 = '/home/enthlinn/BGW320/port/owrt-test/p125_boot.py'
DBG = '/sys/kernel/debug/xrdp_m3'
IFS = {
    12: ('if12', '192.168.1.104', '00-E0-4C-68-00-20'),
    14: ('if14', '192.168.1.171', '00-E0-4C-68-0D-D4'),
    20: ('if20', '192.168.1.100', '00-E0-1A-5C-24-A6'),
    27: ('if27', '192.168.1.101', '00-16-31-F0-79-8D'),
}
BOARD_IP = '192.168.1.77'
BOARD_MAC = '20-78-52-C9-7D-3C'
os.makedirs(LOGDIR, exist_ok=True)


def logpath(name):
    name = re.sub(r'^p222-', '', name)
    if not name.startswith('p224-'):
        name = 'p224-' + name
    if not name.endswith(('.txt', '.json')):
        name += '.txt'
    return os.path.join(LOGDIR, name)


p220.logpath = logpath


def save(name, text):
    with open(logpath(name), 'w') as f:
        f.write(text)


def note(s):
    print(s, flush=True)


def sh(cmd, timeout=60.0, name=None):
    return p220.sh(cmd, timeout, name)


def _dec(b):
    if b is None:
        return ''
    if isinstance(b, str):
        return b
    try:
        return b.decode('utf-8')
    except UnicodeDecodeError:
        return b.decode('gbk', errors='replace')


def ps_cmd(cmd, timeout=120):
    full = "$OutputEncoding=[Console]::OutputEncoding=[System.Text.Encoding]::UTF8; " + cmd
    p = subprocess.run([PS, '-NoProfile', '-Command', full], capture_output=True, timeout=timeout)
    return _dec(p.stdout) + _dec(p.stderr)


def ps_file(script, params, timeout=120, tag='ps'):
    args = [PS, '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', script] + [str(x) for x in params]
    try:
        p = subprocess.run(args, capture_output=True, timeout=timeout)
        out = _dec(p.stdout) + _dec(p.stderr)
        rc = p.returncode
    except subprocess.TimeoutExpired as e:
        out = _dec(e.stdout) + _dec(e.stderr) + '\nTIMEOUT'
        rc = 124
    save(tag, out)
    return out, rc


def ps_kv_lines(text):
    out = []
    for l in text.splitlines():
        l = l.strip()
        m = re.match(r'^(P222_\w+|HWPERF_\w+)\s*(.*)$', l)
        if not m:
            continue
        kv = {}
        for k, v in re.findall(r'(\w+)=([^\s]+)', m.group(2)):
            kv[k] = v
        out.append({'kind': m.group(1), 'kv': kv, 'raw': l})
    return out


def parse_ps_events(text):
    ev = {}
    for e in ps_kv_lines(text):
        ev.setdefault(e['kind'], []).append(e['kv'])
    return ev


def adapter_stats(idx):
    cmd = ("$s=Get-NetAdapter -InterfaceIndex %d | Get-NetAdapterStatistics; "
           "\"rxB=$($s.ReceivedBytes) rxP=$([int64]$s.ReceivedUnicastPackets+[int64]$s.ReceivedBroadcastPackets+[int64]$s.ReceivedMulticastPackets) "
           "txB=$($s.SentBytes) txP=$([int64]$s.SentUnicastPackets+[int64]$s.SentBroadcastPackets+[int64]$s.SentMulticastPackets) "
           "rxUni=$($s.ReceivedUnicastPackets) rxBC=$($s.ReceivedBroadcastPackets) rxMC=$($s.ReceivedMulticastPackets)\"" % idx)
    t = ps_cmd(cmd, 30)
    d = {}
    for k, v in re.findall(r'(\w+)=([0-9]+)', t):
        d[k] = int(v)
    d['_raw'] = t.strip()
    return d


def host_baseline(tag='host-pre'):
    cmd = ("Get-NetAdapter -InterfaceIndex 12,14,20,27 | Select-Object InterfaceIndex,Name,Status,LinkSpeed,MacAddress | Format-Table -Auto | Out-String -Width 200; "
           "Get-NetIPAddress -AddressFamily IPv4 | Where-Object {$_.InterfaceIndex -in 12,14,20,27} | Select-Object InterfaceIndex,IPAddress,PrefixLength | Format-Table -Auto | Out-String; "
           "Get-NetRoute -AddressFamily IPv4 | Where-Object {$_.DestinationPrefix -like '192.168.1.*' -or $_.DestinationPrefix -like '10.0.0*'} | Select-Object InterfaceIndex,DestinationPrefix,NextHop,RouteMetric | Format-Table -Auto | Out-String -Width 200")
    t = ps_cmd(cmd, 60)
    save(tag, t)
    return t


def netdev_parse(text):
    d = {}
    cur = None
    for l in text.splitlines():
        m = re.match(r'\s*([\w-]+):\s*(.*)$', l)
        if not m:
            continue
        name = m.group(1)
        if name not in ('m3lan0', 'm3lan1', 'm3lan4', 'm3sfp0', 'br-lan', 'wl0', 'wl1', 'wl2'):
            continue
        f = m.group(2).split()
        if len(f) >= 16:
            d[name] = {'rxB': int(f[0]), 'rxP': int(f[1]), 'rxErr': int(f[2]), 'rxDrop': int(f[3]),
                       'txB': int(f[8]), 'txP': int(f[9]), 'txErr': int(f[10]), 'txDrop': int(f[11])}
    return d


def irq_parse(text):
    d = {}
    for l in text.splitlines():
        m = re.match(r'\s*(\d+):\s+(.*)$', l)
        if not m:
            continue
        nums = [int(x) for x in m.group(2).split() if x.isdigit()]
        d[m.group(1)] = sum(nums)
    return d


def cpu_parse(text):
    d = {}
    for l in text.splitlines():
        if not l.startswith('cpu'):
            continue
        f = l.split()
        if len(f) < 8:
            continue
        try:
            vals = [int(x) for x in f[1:9]]
        except ValueError:
            continue
        d[f[0]] = {'user': vals[0], 'nice': vals[1], 'system': vals[2], 'idle': vals[3],
                   'iowait': vals[4], 'irq': vals[5], 'softirq': vals[6], 'steal': vals[7],
                   'total': sum(vals), 'idle_all': vals[3] + vals[4]}
    return d


def parse_delta(pre, post, keys):
    out = {}
    for k in keys:
        a = pre.get(k, {}); b = post.get(k, {})
        if a and b:
            out[k] = {f: b[f] - a[f] for f in b}
    return out


def cpu_delta(a, b):
    dt = b['total'] - a['total']
    if dt <= 0:
        return {}
    return {'total_ticks': dt,
            'idle_pct': round(100.0 * (b['idle_all'] - a['idle_all']) / dt, 2),
            'softirq_pct': round(100.0 * (b['softirq'] - a['softirq']) / dt, 2),
            'system_pct': round(100.0 * (b['system'] - a['system']) / dt, 2),
            'irq_pct': round(100.0 * (b['irq'] - a['irq']) / dt, 2)}


def counters_cmd():
    return ("echo ===STAT; head -1 /proc/stat; echo ===DEV; grep -E 'm3lan|m3sfp|br-lan' /proc/net/dev; "
            "echo ===IRQ; grep -E '^ *(36|39|40|52|53|54):' /proc/interrupts")


def sample_cmd(seconds):
    c = counters_cmd()
    return c.replace('echo ===STAT', 'echo ===S0-STAT', 1).replace('echo ===DEV', 'echo ===S0-DEV', 1).replace('echo ===IRQ', 'echo ===S0-IRQ', 1).replace('echo ===BBH', 'echo ===S0-BBH', 1) + \
        "\nsleep " + str(seconds) + "\n" + \
        c.replace('echo ===STAT', 'echo ===S1-STAT', 1).replace('echo ===DEV', 'echo ===S1-DEV', 1).replace('echo ===IRQ', 'echo ===S1-IRQ', 1).replace('echo ===BBH', 'echo ===S1-BBH', 1)


def combine_counters(t0, t1):
    a = split_sections(t0)
    b = split_sections(t1)
    lines = []
    for label, d in (('S0', a), ('S1', b)):
        for k in ('STAT', 'DEV', 'IRQ', 'BBH'):
            lines.append('===%s-%s' % (label, k))
            lines.extend(d.get(k, '').splitlines())
    return '\n'.join(lines)


def split_sections(text):
    out = {}
    cur = None
    for l in text.splitlines():
        m = re.match(r'^===([A-Za-z0-9_-]+)$', l.strip())
        if m:
            cur = m.group(1)
            out[cur] = []
        elif cur is not None:
            out[cur].append(l)
    return {k: '\n'.join(v) for k, v in out.items()}


def parse_sample(text):
    s = split_sections(text)
    pre = {'dev': netdev_parse(s.get('S0-DEV', '')), 'irq': irq_parse(s.get('S0-IRQ', '')), 'cpu': cpu_parse(s.get('S0-STAT', '')), 'bbh': s.get('S0-BBH', '')}
    post = {'dev': netdev_parse(s.get('S1-DEV', '')), 'irq': irq_parse(s.get('S1-IRQ', '')), 'cpu': cpu_parse(s.get('S1-STAT', '')), 'bbh': s.get('S1-BBH', '')}
    res = {'dev_delta': parse_delta(pre['dev'], post['dev'], list(pre['dev'].keys())),
           'irq_delta': {k: post['irq'].get(k, 0) - pre['irq'].get(k, 0) for k in ('36', '39', '40', '52', '53', '54')},
           'cpu_delta': cpu_delta(pre['cpu'].get('cpu', {}), post['cpu'].get('cpu', {})),
           'bbh_pre': pre['bbh'], 'bbh_post': post['bbh']}
    for c in ('cpu0', 'cpu1', 'cpu2', 'cpu3'):
        if c in pre['cpu'] and c in post['cpu']:
            res.setdefault('percpu', {})[c] = cpu_delta(pre['cpu'][c], post['cpu'][c])
    return res


def board_quick(tag):
    txt = sh("echo ===STAT; head -1 /proc/stat; echo ===DEV; grep -E 'm3lan|m3sfp|br-lan' /proc/net/dev; echo ===IRQ; grep -E '^ *(36|39|40|52|53|54):' /proc/interrupts", 35, 'p222-' + tag)
    s = split_sections(txt)
    return {'dev': netdev_parse(s.get('DEV', '')), 'irq': irq_parse(s.get('IRQ', '')), 'cpu': cpu_parse(s.get('STAT', '')), 'raw': txt}


def board_bootcheck(tag='bootcheck'):
    cmds = {
        'id': 'uname -r; cat /proc/cmdline; uptime',
        'overlay': "grep xrdp_m3_probe /etc/modules.d/60-xrdp-m3",
        'loaded': "dmesg | grep -Ei 'm3-.*loaded|p224.*loaded|p224s.*loaded|xrdp_m3.*loaded|dp3b loaded' | tail -20",
        'params': "for f in /sys/module/xrdp_m3_probe/parameters/*; do echo $f=$(cat $f 2>/dev/null); done",
        'dbglist': "ls " + DBG + " 2>&1",
        'loaded_full': "dmesg | grep -Ei 'm3-.*loaded|p224.*loaded|p224s.*loaded|xrdp_m3.*loaded|bridge_fdb|arl_learn' | head -60",
        'dmesg_head': "dmesg | grep -E 'xrdp_m3|m2|m3lan|m3sfp|arl|bridge|TSO|MCA' | head -120",
        'links': "ip link show 2>&1; echo ===ADDR; ip -4 addr show 2>&1",
        'br': "brctl show 2>&1; echo ===SHOWMACS; brctl showmacs br-lan 2>&1 | head -80",
        'wl': "iw dev 2>&1; echo ===WIFI; wifi status 2>&1 | head -50; echo ===HOSTAPD; pgrep -a hostapd 2>&1",
        'tools': "for x in bridge brctl ip iw wget nc ping ssh dropbear; do command -v $x || echo NO_$x; done",
        'arl': "cat " + DBG + "/arl_dump 2>&1",
        'm1bridge': "cat " + DBG + "/m1_bridge 2>&1 | head -60",
        'm2fc': "dd if=" + DBG + "/m2_fc bs=32768 count=1 2>/dev/null",
        'irq': "grep -E '^[[:space:]]*(36|39|40|52|53|54):' /proc/interrupts",
        'dev': "grep -E 'm3lan0|m3lan1|m3lan4|m3sfp0|br-lan|wl0|wl1|wl2' /proc/net/dev",
        'oops': "dmesg | grep -Ei 'Oops|BUG:|WARNING:|Call Trace|lockdep|Kernel panic' | tail -30",
        'mmc': "grep -i mmc /proc/mounts; grep -i mmcblk /proc/cmdline; ls /dev/mmcblk* 2>&1 | head",
        'fdb': "bridge fdb show br br-lan 2>&1 | head -80; echo ===BRCTL; brctl showmacs br-lan 2>&1",
    }
    out = {}
    for k, c in cmds.items():
        t = sh(c, 45 if k == 'm2fc' else 30, 'p222-%s-%s' % (tag, k))
        out[k] = t
        note('BOOT[%s]: %s' % (k, ' | '.join(p220.clean(t))[:700]))
    save(tag + '-all', json.dumps(out, indent=2))
    return out


def fdb_macs(text):
    macs = {}
    for l in text.splitlines():
        m = re.search(r'(?i)\b([0-9a-f]{2}(?::[0-9a-f]{2}){5})\b', l)
        if not m:
            continue
        mac = m.group(1).lower()
        vm = re.search(r'vport=(\d+)', l)
        pm = re.search(r'\b(port\s+\S+|m3lan\d|m3sfp0|vport\s*\d+)\b', l)
        if vm:
            macs[mac] = {'vport': int(vm.group(1)), 'line': l.strip()}
        elif pm:
            macs[mac] = {'port': pm.group(1), 'line': l.strip()}
        else:
            macs[mac] = {'line': l.strip()}
    return macs


def arl_snapshot(tag):
    t = sh("cat " + DBG + "/arl_dump 2>&1", 30, 'p222-' + tag + '-arl')
    return t


def dmesg_filter(pattern, tag, tail=80):
    return sh("dmesg | grep -Ei '%s' | tail -%d" % (pattern, tail), 30, 'p222-' + tag + '-dmesg')


def run_udp(tag, srcif, srcip, dstif, dstmac, dstip, duration=0, packets=0, interval_ms=0,
            payload=1400, pktmon=False, broadcast=False, multicast=False, timeout=120):
    args = ['-SrcIf', srcif, '-SrcIp', srcip, '-SrcPort', '0', '-DstIf', dstif, '-DstMac', dstmac,
            '-DstIp', dstip, '-DstPort', '54321', '-PayloadBytes', payload, '-Tag', tag]
    if broadcast:
        args += ['-Broadcast']
    elif multicast:
        args += ['-Multicast']
    if duration:
        args += ['-DurationSec', duration]
    if packets:
        args += ['-Packets', packets]
    if interval_ms:
        args += ['-IntervalMs', interval_ms]
    if pktmon:
        args += ['-Pktmon', '-PktmonWaitMs', '6000']
    out, rc = ps_file(UDP_PS, args, timeout=timeout, tag='p222-' + tag + '-ps')
    ev = parse_ps_events(out)
    res = {'tag': tag, 'args': args, 'rc': rc, 'events': ev}
    send = ev.get('HWPERF_SEND', [{}])[-1]
    res['send'] = send
    res['max_mbps'] = float(send.get('mbps', 0)) if send.get('mbps') else None
    res['packets_sent'] = int(send.get('packets', 0)) if send.get('packets') else 0
    res['stats'] = ev.get('HWPERF_STATS', [{}])[-1]
    note('UDP[%s] rc=%s send=%s stats=%s' % (tag, rc, send, res['stats']))
    return res


def start_udp_bg(tag, srcif, srcip, dstif, dstmac, dstip, duration, payload=1400):
    args = [PS, '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', UDP_PS,
            '-SrcIf', str(srcif), '-SrcIp', srcip, '-SrcPort', '0', '-DstIf', str(dstif),
            '-DstMac', dstmac, '-DstIp', dstip, '-DstPort', '54321',
            '-PayloadBytes', str(payload), '-DurationSec', str(duration), '-Tag', tag]
    return subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding='utf-8', errors='replace')


def pair_bench(name, srcif, dstif, duration=20, sample_s=8, bidir=False):
    srcname, srcip, srcmac = IFS[srcif]
    dstname, dstip_real, dstmac = IFS[dstif]
    res = {'name': name, 'srcif': srcif, 'dstif': dstif, 'duration': duration}
    ad_pre = {i: adapter_stats(i) for i in set((srcif, dstif))}
    b0 = board_quick(name + '-pre')
    procs = []
    try:
        if bidir:
            # opposite direction uses a different fake IP on the other iface
            fake_ab = '192.168.1.%d' % (222 + (srcif + dstif) % 4)
            fake_ba = '192.168.1.%d' % (232 + (srcif + dstif) % 4)
            t1 = name + '-ab'; t2 = name + '-ba'
            p1 = start_udp_bg(t1, srcif, srcip, dstif, dstmac, fake_ab, duration)
            p2 = start_udp_bg(t2, dstif, dstip_real, srcif, srcmac, fake_ba, duration)
            procs = [(t1, p1), (t2, p2)]
            res['directions'] = [t1, t2]
        else:
            fake = '192.168.1.%d' % (222 + (srcif + dstif) % 4)
            t1 = name
            procs = [(t1, start_udp_bg(t1, srcif, srcip, dstif, dstmac, fake, duration))]
            res['directions'] = [t1]
        time.sleep(2.0)
        st0 = sh(counters_cmd(), 35, 'p222-' + name + '-s0')
        sh('sleep %d' % sample_s, sample_s + 15, 'p222-' + name + '-sleep')
        st1 = sh(counters_cmd(), 35, 'p222-' + name + '-s1')
        st = combine_counters(st0, st1)
        save('p222-' + name + '-sample', st)
        res['sample'] = parse_sample(st)
        res['sample_raw'] = st
        note('PAIR[%s] sample cpu=%s irq=%s' % (name, res['sample'].get('cpu_delta'), res['sample'].get('irq_delta')))
        for t, p in procs:
            try:
                out, _ = p.communicate(timeout=duration + 60)
            except subprocess.TimeoutExpired:
                p.kill(); out, _ = p.communicate()
            save('p222-' + t + '-ps', out)
            ev = parse_ps_events(out)
            res.setdefault('udp', {})[t] = {'events': ev, 'send': ev.get('HWPERF_SEND', [{}])[-1], 'stats': ev.get('HWPERF_STATS', [{}])[-1]}
    finally:
        for t, p in procs:
            if p.poll() is None:
                p.kill()
    ad_post = {i: adapter_stats(i) for i in set((srcif, dstif))}
    b1 = board_quick(name + '-post')
    res['host_stats_delta'] = {str(i): {k: ad_post[i].get(k, 0) - ad_pre[i].get(k, 0) for k in ('rxB', 'rxP', 'rxUni', 'rxBC', 'rxMC', 'txB', 'txP')} for i in ad_pre}
    bed = parse_delta(b0['dev'], b1['dev'], list(b0['dev'].keys()))
    res['board_dev_delta_total'] = bed
    res['board_irq_delta_total'] = {k: b1['irq'].get(k, 0) - b0['irq'].get(k, 0) for k in ('36', '39', '40', '52', '53', '54')}
    res['board_cpu_delta_sample'] = res.get('sample', {}).get('cpu_delta')
    save('p222-' + name + '-result', json.dumps(res, indent=2))
    return res



def sync_scripts():
    for n in ('p222_udp.ps1', 'p222_move.ps1'):
        src = os.path.join('/home/enthlinn/BGW320/port/owrt-test', n)
        dst = os.path.join('/mnt/c/temp/m8-e3', n)
        try:
            if os.path.exists(src):
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                shutil.copyfile(src, dst)
        except Exception as e:
            note('SYNC_SCRIPT_ERR %s %s' % (n, e))


def parse_arl(text):
    res = {'raw': text}
    pats = {
        'arl_learn': r'arl_learn=(\d+)', 'tracked': r'tracked=(\d+)',
        'learned': r'learn\(learned=(\d+)', 'fail': r'learn\([^)]*fail=(\d+)',
        'skip': r'learn\([^)]*skip=(\d+)', 'moved': r'learn\([^)]*moved=(\d+)',
        'add_fail': r'add_fail=(\d+)', 'del_err': r'del_err=(\d+)',
        'static_n': r'static_n=(\d+)', 'static_kept': r'static_kept=(\d+)',
        'arl_age_sec': r'arl_age_sec=(\d+)',
        'age_ticks': r'age\(ticks=(\d+)', 'age_kept': r'age\([^)]*kept=(\d+)',
        'age_removed': r'age\([^)]*removed=(\d+)', 'age_errors': r'age\([^)]*errors=(\d+)',
        'lan_only': r'lan_only=(\d+)', 'bridge_sync': r'bridge_sync=(\d+)',
        'fdb_sync': r'fdb_sync=(\d+)', 'updates': r'updates=(\d+)',
        'cleared': r'cleared=(\d+)', 'fdb_pins': r'fdb_pins=(\d+)',
        'pin_skip': r'pin_skip=(\d+)', 'skip_local': r'skip_local=(\d+)',
        'skip_unbridged': r'skip_unbridged=(\d+)',
        'mc': r'rx\(mc=(\d+)', 'bc': r'rx\([^)]*bc=(\d+)',
        'unk_da': r'rx\([^)]*unk_da=(\d+)', 'unk_sa': r'rx\([^)]*unk_sa=(\d+)',
        'flow': r'rx\([^)]*flow=(\d+)',
        'valid': r'valid=(\d+)/',
    }
    for k, pat in pats.items():
        m = re.search(pat, text)
        if m:
            try:
                res[k] = int(m.group(1))
            except Exception:
                pass
    m = re.search(r'notify=(\d+)/(\d+)/(\d+)', text)
    res['notify'] = [int(x) for x in m.groups()] if m else None
    m = re.search(r'ev=(\d+)/(\d+)/(\d+)', text)
    res['ev'] = [int(x) for x in m.groups()] if m else None
    m = re.search(r'members=(0x[0-9a-fA-F]+)', text)
    res['members'] = int(m.group(1), 16) if m else None
    m = re.search(r'iso=([0-9a-fA-Fx/]+)', text)
    res['iso'] = [int(x, 16) for x in m.group(1).split('/') if x] if m else []
    entries = {}
    for line in text.splitlines():
        if 'ARL[' in line:
            mm = re.search(r'\bmac=([0-9a-fA-F:]{17})', line)
            mv = re.search(r'\bvport=(\d+)', line)
            ms = re.search(r'\bstatic=(\d+)', line)
            ma = re.search(r'\baging=(\d+)', line)
            if mm and mv:
                entries[mm.group(1).lower()] = {
                    'vport': int(mv.group(1)),
                    'static': int(ms.group(1)) if ms else None,
                    'aging': int(ma.group(1)) if ma else None,
                    'line': line.strip(),
                }
    res['entries'] = entries
    return res


def compact_arl(p):
    return {k: v for k, v in p.items() if k != 'raw'}


def dmesg_hygiene(tag='hyg'):
    out = {}
    out['raw_bytes'] = sh("dmesg | wc -c", 15, 'p222-%s-bytes' % tag)
    out['skip_raw'] = sh("dmesg | grep -c 'arl_learn: skip' || true", 15, 'p222-%s-skip' % tag)
    out['poll_raw'] = sh("dmesg | grep -c 'poll\\[' || true", 15, 'p222-%s-poll' % tag)
    out['marker_raw'] = sh("dmesg | grep -Ei 'm3-.*loaded|p224.*loaded|p224s.*loaded|xrdp_m3.*loaded' | head -5", 15, 'p222-%s-marker' % tag)
    out['oops_raw'] = sh("dmesg | grep -Ec 'Oops|BUG:' || true", 15, 'p222-%s-oops' % tag)
    out['head'] = sh("dmesg | head -3", 15, 'p222-%s-head' % tag)
    out['tail'] = sh("dmesg | tail -12", 15, 'p222-%s-tail' % tag)
    out['noise'] = sh("dmesg | grep -Ei 'skip same_vport|poll\\[' | tail -20", 15, 'p222-%s-noise' % tag)

    def _n(v):
        m = re.search(r'(\d+)', v or '')
        return int(m.group(1)) if m else None
    out['bytes_n'] = _n(out['raw_bytes'])
    out['skip_n'] = _n(out['skip_raw'])
    out['poll_n'] = _n(out['poll_raw'])
    out['oops_n'] = _n(out['oops_raw'])
    out['marker'] = out['marker_raw'].strip()
    out['marker_present'] = bool(out['marker']) and ('loaded' in out['marker'].lower())
    out['clean_legacy'] = (out['skip_n'] == 0 and out['poll_n'] == 0)
    out['clean'] = bool(out['skip_n'] is not None and out['skip_n'] <= 1 and out['poll_n'] is not None and out['poll_n'] <= 20 and out['marker_present'] and out['oops_n'] == 0)
    save('p222-%s-hygiene' % tag, json.dumps(out, indent=2))
    note('HYGIENE[%s] bytes=%s skip=%s poll=%s marker=%s oops=%s clean=%s (legacy=%s)' % (
        tag, out['bytes_n'], out['skip_n'], out['poll_n'], out['marker_present'], out['oops_n'], out['clean'], out['clean_legacy']))
    return out


def wait_host_up(idx, timeout=20):
    t0 = time.time()
    while time.time() - t0 < timeout:
        t = ps_cmd("(Get-NetAdapter -InterfaceIndex %d).Status" % idx, 10)
        if 'Up' in t:
            return True
        time.sleep(1)
    return False


VPORTS = {'m3lan0': 1, 'm3lan1': 2, 'm3lan4': 5, 'm3sfp0': 0}


def parse_brctl(show, showmacs, showstp='', ifmacs=None):
    portmap = {}
    # 1) some brctl show variants list "ifname port forwarding"
    for l in show.splitlines():
        m = re.match(r'^\s*(\S+)\s+(\d+)\s+forwarding\s*$', l)
        if m:
            portmap[int(m.group(2))] = m.group(1)
    # 2) real ImmortalWrt busybox brctl: `port N (ifname)` in showstp
    for l in (showstp or '').splitlines():
        m = re.search(r'port\s+(\d+)\s*\(([^)]+)\)', l)
        if m:
            portmap[int(m.group(1))] = m.group(2).strip()
    rows = []
    localmacs = {}
    for l in showmacs.splitlines():
        m = re.match(r'^\s*(\d+)\s+([0-9a-fA-F:]{17})\s+(yes|no)\s*', l)
        if not m:
            continue
        port = int(m.group(1)); mac = m.group(2).lower(); local = (m.group(3) == 'yes')
        rows.append((port, mac, local))
        if local:
            localmacs.setdefault(port, mac)
    # 3) fallback: map local bridge-port MACs to interface MACs
    if ifmacs:
        inv = {v.lower(): k for k, v in ifmacs.items() if v}
        for port, mac in localmacs.items():
            if port not in portmap and mac in inv:
                portmap[port] = inv[mac]
    entries = {}
    for port, mac, local in rows:
        ifn = portmap.get(port)
        entries[mac] = {'port': port, 'ifname': ifn, 'vport': VPORTS.get(ifn), 'local': local}
    return {'portmap': portmap, 'entries': entries}


def bridge_view(tag):
    show = sh("brctl show br-lan 2>&1", 20, 'p222-%s-brctl-show' % tag)
    showstp = sh("brctl showstp br-lan 2>&1", 20, 'p222-%s-brctl-showstp' % tag)
    macs = sh("brctl showmacs br-lan 2>&1", 20, 'p222-%s-brctl-macs' % tag)
    ifmacs = {}
    for ifn in ('m3lan0', 'm3lan1', 'm3lan4', 'm3sfp0', 'wl0', 'wl1', 'wl2'):
        t = sh("cat /sys/class/net/%s/address 2>/dev/null" % ifn, 5, 'p222-%s-ifmac-%s' % (tag, ifn)).strip().lower()
        if re.match(r'^[0-9a-f]{2}(:[0-9a-f]{2}){5}$', t):
            ifmacs[ifn] = t
    b = parse_brctl(show, macs, showstp, ifmacs)
    b.update({'show': show, 'showstp': showstp, 'showmacs': macs, 'ifmacs': ifmacs})
    return b


def wait_br_forward(ifn='m3sfp0', timeout=35):
    def _state(txt):
        vals = re.findall(r'^\s*(\d+)\s*$', txt or '', re.M)
        return int(vals[-1]) if vals else None
    t0 = time.time(); last = None; sv = None
    while time.time() - t0 < timeout:
        last = sh("cat /sys/class/net/%s/brport/state 2>&1" % ifn, 8, 'p222-%s-brstate' % ifn).strip()
        sv = _state(last)
        if sv == 3:
            return True, round(time.time() - t0, 1), last
        time.sleep(2)
    return False, round(time.time() - t0, 1), (sv if sv is not None else last)


def sfp_setup(tag='sfpsetup', expect=True):
    out = {'expect': expect}
    out['up'] = sh("ip link set m3sfp0 up 2>&1; sleep 4; ip link show m3sfp0 2>&1", 25, 'p222-%s-up' % tag)
    out['carrier'] = sh("cat /sys/class/net/m3sfp0/carrier 2>&1", 10, 'p222-%s-carrier' % tag).strip()
    out['master_before'] = sh("readlink /sys/class/net/m3sfp0/master 2>&1", 10, 'p222-%s-master0' % tag).strip()
    if 'br-lan' not in out['master_before']:
        out['addif'] = sh("brctl addif br-lan m3sfp0 2>&1; sleep 1; readlink /sys/class/net/m3sfp0/master 2>&1", 25, 'p222-%s-addif' % tag)
        master = out['addif'].strip().splitlines()[-1].strip() if out['addif'].strip() else ''
        if 'br-lan' not in master:
            out['addif2'] = sh("ip link set m3sfp0 master br-lan 2>&1; sleep 1; readlink /sys/class/net/m3sfp0/master 2>&1", 25, 'p222-%s-addif2' % tag)
    out['master'] = sh("readlink /sys/class/net/m3sfp0/master 2>&1", 10, 'p222-%s-master1' % tag).strip()
    out['brport_state_initial'] = sh("cat /sys/class/net/m3sfp0/brport/state 2>&1", 10, 'p222-%s-brport0' % tag).strip()
    out['forwarding_ok'], out['forwarding_wait_s'], out['brport_state'] = wait_br_forward('m3sfp0', 35)
    out['br'] = sh("brctl show br-lan 2>&1", 20, 'p222-%s-br' % tag)
    out['host_if27_up'] = wait_host_up(27, 20)
    a = arl_snapshot('%s-arl' % tag)
    p = parse_arl(a)
    out['arl'] = compact_arl(p)
    out['members'] = p.get('members')
    out['iso'] = p.get('iso')
    out['lan_only'] = p.get('lan_only')
    iso0 = p['iso'][0] if p.get('iso') else None
    # p224 product overlay is bridge_lan_only=1 (vport1/WAN excluded); p224l A/B is lan_only=0.
    # Derive expected membership/iso from actual lan_only (fallback: infer from members).
    lan_only = p.get('lan_only')
    if lan_only is None:
        lan_only = 1 if p.get('members') == 0x25 else 0
    out['lan_only'] = lan_only
    exp_members = 0x25 if lan_only == 1 else 0x27
    exp_iso = [0] * 6
    for v in range(6):
        if exp_members & (1 << v):
            exp_iso[v] = exp_members & ~(1 << v)
    out['expected_members'] = hex(exp_members)
    out['expected_iso'] = [hex(x) for x in exp_iso]
    iso = p.get('iso') or []
    out['ok_members'] = (p.get('members') == exp_members)
    out['ok_iso0'] = bool(iso0 is not None and (iso0 & exp_iso[0]) == exp_iso[0])
    out['ok_iso_exact'] = bool(all((iso[i] if i < len(iso) else 0) == exp_iso[i] for i in range(6)))
    out['ok_iso1_zero'] = (lan_only != 1) or ((iso[1] if len(iso) > 1 else 0) == 0)
    out['ok_master'] = ('br-lan' in (out['master'] or ''))
    out['ok'] = bool(out['ok_members'] and out['ok_iso0'] and out['ok_iso_exact'] and out['ok_iso1_zero'] and out['ok_master'] and out.get('forwarding_ok'))
    out['arl_raw_head'] = a[:4000]
    out['dmesg_sfp'] = sh(r"dmesg | grep -Ei 'bridge sync|bridge hash|sfp_arl|sfp_bridge|fdb_sync|lan_only|vport_cfg\[0\]' | tail -40", 15, 'p222-%s-dmesg' % tag)
    save('p222-%s-result' % tag, json.dumps(out, indent=2))
    note('SFP_SETUP[%s] carrier=%s master=%s state=%s host27up=%s lan_only=%s members=%s iso=%s expect_m=%s expect_iso=%s ok=%s (expect=%s)' % (
        tag, out['carrier'], out['master'], out['brport_state'], out['host_if27_up'], lan_only,
        out['members'], out['iso'], out['expected_members'], out['expected_iso'], out['ok'], expect))
    return out


def learn_hosts(tag='learn'):
    out = {'udp': {}}
    for idx in (12, 14, 20, 27):
        if idx == 27:
            wait_host_up(27, 15)
        r = run_udp('learn-%s-%d' % (tag, idx), idx, IFS[idx][1], 20, BOARD_MAC, BOARD_IP,
                    packets=2, interval_ms=50, payload=64, timeout=45)
        out['udp'][str(idx)] = r
    time.sleep(2)
    a = arl_snapshot('learn-%s' % tag)
    p = parse_arl(a)
    out['arl'] = compact_arl(p)
    out['entries'] = sorted(p.get('entries', {}).keys())
    out['has_if'] = {k: (IFS[k][2].replace('-', ':').lower() in p.get('entries', {})) for k in (12, 14, 20, 27)}
    save('p222-learn-%s-result' % tag, json.dumps(out, indent=2))
    note('LEARN[%s] entries=%s has_if=%s' % (tag, out['entries'], out['has_if']))
    return out


def fdb_test(tag='fdb'):
    out = {}
    bv = bridge_view(tag)
    show = bv['show']; macs = bv['showmacs']
    arl_raw = arl_snapshot('%s-arl' % tag)
    p = parse_arl(arl_raw)
    out['brctl_show'] = show
    out['brctl_showstp'] = bv['showstp']
    out['brctl_showmacs'] = macs
    out['ifmacs'] = bv['ifmacs']
    out['arl'] = compact_arl(p)
    out['m1_bridge'] = sh("cat " + DBG + "/m1_bridge 2>&1 | head -50", 20, 'p222-%s-m1bridge' % tag)
    out['have_bridge'] = bool(sh("command -v bridge || true", 10, 'p222-%s-bridge-bin' % tag).strip())
    out['bridge_fdb_cmd'] = sh("bridge fdb show br br-lan 2>&1 | head -80", 20, 'p222-%s-bridge-fdb' % tag) if out['have_bridge'] else 'NO_bridge_tool'
    br = parse_brctl(show, macs, bv['showstp'], bv['ifmacs'])
    out['portmap'] = {str(k): v for k, v in br['portmap'].items()}
    out['brctl_entries'] = br['entries']
    arl_entries = p.get('entries', {})
    mism = []
    for mac, e in br['entries'].items():
        if e['local'] or e['vport'] is None:
            continue
        a = arl_entries.get(mac)
        if not a:
            mism.append({'mac': mac, 'issue': 'in_bridge_not_arl', 'bridge': e})
        elif a['vport'] != e['vport']:
            mism.append({'mac': mac, 'issue': 'vport_mismatch', 'bridge': e, 'arl': a})
    for mac, a in arl_entries.items():
        e = br['entries'].get(mac)
        if not e:
            mism.append({'mac': mac, 'issue': 'in_arl_not_bridge', 'arl': a})
        elif (not e['local']) and e['vport'] is not None and e['vport'] != a['vport']:
            mism.append({'mac': mac, 'issue': 'vport_mismatch', 'bridge': e, 'arl': a})
    out['mismatches'] = mism
    out['sync_ok'] = (len(mism) == 0)
    out['dmesg'] = dmesg_filter('arl|bridge|fdb|notify|sync', '%s-dmesg' % tag, 80)
    if out['have_bridge']:
        r = ps_cmd("bridge -V 2>&1", 10)
        out['bridge_version'] = r
    save('p222-%s-result' % tag, json.dumps(out, indent=2))
    note('FDB[%s] bridge_entries=%d arl_entries=%d mismatches=%d sync_ok=%s bridge_tool=%s' % (
        tag, len(br['entries']), len(arl_entries), len(mism), out['sync_ok'], out['have_bridge']))
    return out


def board_ping_hosts(tag='mgmt'):
    res = {}
    for idx in (14, 20, 12, 27):
        ip = IFS[idx][1]
        t = sh("ping -c 3 -W 2 %s" % ip, 15, 'p222-%s-boardping-%d' % (tag, idx))
        ok = bool(re.search(r'0% packet loss|0% loss', t))
        res[str(idx)] = {'ip': ip, 'ok': ok, 'raw': ' | '.join(p220.clean(t))[-500:]}
    res['host_to_board'] = {}
    for idx in (12, 14, 20, 27):
        if idx == 27:
            wait_host_up(27, 10)
        t = ps_cmd("ping.exe -n 3 -w 1500 -S %s 192.168.1.77" % IFS[idx][1], 20)
        save('p222-%s-hostping-board-%d' % (tag, idx), t)
        ok = bool(('TTL=' in t) and (('(0%' in t) or ('0% ' in t) or ('丢失 = 0' in t)))
        res['host_to_board'][str(idx)] = {'ip': IFS[idx][1], 'ok': ok, 'raw': t[-500:]}
    t2 = ps_cmd("$c=New-Object System.Net.Sockets.TcpClient; try { $c.Client.Bind((New-Object System.Net.IPEndPoint([System.Net.IPAddress]::Parse('192.168.1.100'),0))); $c.Connect('192.168.1.77',22); 'SSH_TCP_OPEN' } catch { 'SSH_TCP_FAIL '+$_.Exception.Message } finally { $c.Close() }", 15)
    save('p222-%s-ssh' % tag, t2)
    res['ssh'] = t2.strip()[-300:]
    return res


def _host_delta(pre, post):
    return {str(i): {k: post[i].get(k, 0) - pre[i].get(k, 0) for k in ('rxB', 'rxP', 'rxUni', 'rxBC', 'rxMC')} for i in pre}


def m2reason_snapshot(tag):
    txt = sh("dd if=/sys/kernel/debug/xrdp_m3/m2_fc bs=32768 count=1 2>/dev/null | grep -E 'm2_reason (full|\\[)'", 25, 'p222-%s-m2reason' % tag) if False else sh("dd if=/sys/kernel/debug/xrdp_m3/m2_fc bs=32768 count=1 2>/dev/null | grep 'm2_reason'", 25, 'p222-%s-m2reason' % tag)
    d = {}
    for m in re.finditer(r'm2_reason\[(\d+)\]=([0-9]+)', txt or ''):
        d[m.group(1)] = int(m.group(2))
    full = re.search(r'm2_reason full=([0-9]+)', txt or '')
    return {'counts': d, 'full': int(full.group(1)) if full else None, 'raw_len': len(txt or '')}


def mc_bc_test():
    res = {}
    for srcif, srcip in ((12, '192.168.1.104'), (20, '192.168.1.100')):
        for name, kw in (('broadcast', {'broadcast': True}), ('multicast', {'multicast': True})):
            key = '%s-%d' % (name, srcif)
            a0 = arl_snapshot('m%s-pre' % key); p0 = parse_arl(a0)
            b0 = board_quick('m%s-pre' % key)
            ad0 = {i: adapter_stats(i) for i in (12, 14, 20, 27)}
            r0 = m2reason_snapshot('m%s-pre' % key)
            r = run_udp('mc-' + key, srcif, srcip, 20,
                        'FF-FF-FF-FF-FF-FF' if name == 'broadcast' else '01-00-5E-01-01-01',
                        '192.168.1.255' if name == 'broadcast' else '239.1.1.1',
                        packets=10, interval_ms=50, pktmon=True, timeout=90, **kw)
            time.sleep(1.5)
            b1 = board_quick('m%s-post' % key)
            a1 = arl_snapshot('m%s-post' % key); p1 = parse_arl(a1)
            ad1 = {i: adapter_stats(i) for i in (12, 14, 20, 27)}
            r1 = m2reason_snapshot('m%s-post' % key)
            rd = {k: r1['counts'].get(k, 0) - r0['counts'].get(k, 0) for k in set(r1['counts']) | set(r0['counts'])}
            rd = {k: v for k, v in rd.items() if v != 0}
            ent = {
                'srcif': srcif, 'udp': r,
                'dev_delta': parse_delta(b0['dev'], b1['dev'], list(b0['dev'].keys())),
                'irq_delta': {k: b1['irq'].get(k, 0) - b0['irq'].get(k, 0) for k in ('36', '39', '40', '52', '53', '54')},
                'arl_rx_delta': {k: p1.get(k, 0) - p0.get(k, 0) for k in ('mc', 'bc', 'unk_da', 'unk_sa')},
                'arl_entries_added': sorted(set(p1.get('entries', {})) - set(p0.get('entries', {}))),
                'host_stats_delta': _host_delta(ad0, ad1),
                'm2reason_before': r0, 'm2reason_after': r1, 'm2reason_delta': rd,
                'arl_before': compact_arl(p0), 'arl_after': compact_arl(p1),
            }
            res[key] = ent
            note('MCBC[%s] irq36=%s arl_delta=%s host=%s m2r_delta=%s' % (key, ent['irq_delta']['36'], ent['arl_rx_delta'], {k: {kk: vv for kk, vv in v.items() if vv} for k, v in ent['host_stats_delta'].items() if any(v.values())}, rd))
            res['_raw_' + key] = {'arl0': a0, 'arl1': a1}
    save('p222-mc-bc-result', json.dumps(res, indent=2))
    return res

def unknown_da_test():
    res = {}
    res['learn'] = learn_hosts('unknown')
    a0 = arl_snapshot('unk-pre'); p0 = parse_arl(a0)
    b0 = board_quick('unk-pre')
    ad0 = {i: adapter_stats(i) for i in (12, 14, 20, 27)}
    ur0 = m2reason_snapshot('unk-pre')
    unk_mac = '02-00-00-00-00-99'
    unk_ip = '192.168.1.229'
    # From LAN member if12/vport5 so the unknown-unicast path goes through ARL (if14/vport1 is
    # excluded from ARL under bridge_lan_only=1 and would go CPU regardless).
    r1 = run_udp('unk-1', 12, '192.168.1.104', 20, unk_mac, unk_ip, packets=2, interval_ms=100, pktmon=True, timeout=90)
    time.sleep(1.5)
    b1 = board_quick('unk-post1')
    a1 = arl_snapshot('unk-post1'); p1 = parse_arl(a1)
    ad1 = {i: adapter_stats(i) for i in (12, 14, 20, 27)}
    dm1 = dmesg_filter('arl|bridge|fdb|unknown|flood', 'unk-post1')
    ur1 = m2reason_snapshot('unk-post1')
    urd = {k: ur1['counts'].get(k, 0) - ur0['counts'].get(k, 0) for k in set(ur1['counts']) | set(ur0['counts'])}
    urd = {k: v for k, v in urd.items() if v != 0}
    res['unknown'] = {
        'udp': r1,
        'dev_delta': parse_delta(b0['dev'], b1['dev'], list(b0['dev'].keys())),
        'irq_delta': {k: b1['irq'].get(k, 0) - b0['irq'].get(k, 0) for k in ('36', '39', '40', '52', '53', '54')},
        'arl_rx_delta': {k: p1.get(k, 0) - p0.get(k, 0) for k in ('unk_da', 'unk_sa', 'mc', 'bc')},
        'arl_entries_added': sorted(set(p1.get('entries', {})) - set(p0.get('entries', {}))),
        'unknown_mac_learned': unk_mac.replace('-', ':').lower() in p1.get('entries', {}),
        'host_stats_delta': _host_delta(ad0, ad1),
        'arl_before': compact_arl(p0), 'arl_after': compact_arl(p1),
        'dmesg': dm1,
        'm2reason_before': ur0, 'm2reason_after': ur1, 'm2reason_delta': urd,
    }
    res['_raw_unknown'] = {'arl0': a0, 'arl1': a1}
    note('UNKNOWN dev_delta=%s irq36=%s arl=%s learned=%s' % (
        res['unknown']['dev_delta'], res['unknown']['irq_delta']['36'], res['unknown']['arl_rx_delta'], res['unknown']['unknown_mac_learned']))
    # known unicast to if20 MAC (must be in ARL after learn)
    sh("ping -c 2 -W 2 192.168.1.100", 12, 'p222-unk-boardping-if20')
    a2 = arl_snapshot('known-pre'); p2 = parse_arl(a2)
    b2 = board_quick('known-pre')
    ad2 = {i: adapter_stats(i) for i in (12, 14, 20, 27)}
    # Known unicast LAN member -> LAN member (if12 -> if20) to verify hardware direct path.
    r2 = run_udp('known-1', 12, '192.168.1.104', 20, IFS[20][2], '192.168.1.230', packets=5, interval_ms=100, pktmon=True, timeout=90)
    time.sleep(1.5)
    b3 = board_quick('known-post')
    a3 = arl_snapshot('known-post'); p3 = parse_arl(a3)
    ad3 = {i: adapter_stats(i) for i in (12, 14, 20, 27)}
    res['known'] = {
        'udp': r2,
        'dev_delta': parse_delta(b2['dev'], b3['dev'], list(b2['dev'].keys())),
        'irq_delta': {k: b3['irq'].get(k, 0) - b2['irq'].get(k, 0) for k in ('36', '39', '40', '52', '53', '54')},
        'arl_rx_delta': {k: p3.get(k, 0) - p2.get(k, 0) for k in ('unk_da', 'unk_sa', 'mc', 'bc')},
        'host_stats_delta': _host_delta(ad2, ad3),
        'if20_in_arl_before': IFS[20][2].replace('-', ':').lower() in p2.get('entries', {}),
        'arl_after': compact_arl(p3),
    }
    res['_raw_known'] = {'arl2': a2, 'arl3': a3}
    note('KNOWN dev_delta=%s irq36=%s host=%s' % (res['known']['dev_delta'], res['known']['irq_delta']['36'], res['known']['host_stats_delta']))
    save('p222-unknown-bc-result', json.dumps(res, indent=2))
    return res


def station_move_test():
    res = {}
    A, B = 20, 12
    macs_pre = ps_cmd("(Get-NetAdapter -InterfaceIndex 20,12 | ForEach-Object { $_.ifIndex.ToString()+'='+$_.MacAddress }) -join ';'", 20)
    res['host_macs_pre'] = macs_pre.strip()
    res['backup_pre'] = ps_cmd("Test-Path 'C:\\temp\\m8-e3\\p222-move-backup-20-12.txt'", 15).strip()
    if res['backup_pre'].lower().startswith('true'):
        out0, rc0 = ps_file(MOVE_PS, ['-Action', 'restore', '-A', str(A), '-B', str(B)], timeout=80, tag='p222-move-pre-restore')
        res['pre_restore_out'] = out0; res['pre_restore_rc'] = rc0
    st0, _ = ps_file(MOVE_PS, ['-Action', 'status', '-A', str(A), '-B', str(B)], timeout=60, tag='p222-move-status0')
    a0 = arl_snapshot('move-pre')
    out, rc = ps_file(MOVE_PS, ['-Action', 'move', '-A', str(A), '-B', str(B)], timeout=90, tag='p222-move-move')
    res['move_out'] = out; res['move_rc'] = rc
    res['move_done'] = ('P222_MOVE_DONE' in out) or ('P222_MOVE_VERIFY_OK' in out)
    try:
        time.sleep(2)
        res['host_macs_mid'] = ps_cmd("(Get-NetAdapter -InterfaceIndex 20,12 | ForEach-Object { $_.ifIndex.ToString()+'='+$_.MacAddress }) -join ';'", 20).strip()
        res['backup_after_move'] = ps_cmd("Test-Path 'C:\\temp\\m8-e3\\p222-move-backup-20-12.txt'", 15).strip()
        for idx in (12, 20):
            run_udp('move-learn-%d' % idx, idx, IFS[idx][1], 20, BOARD_MAC, BOARD_IP, packets=2, interval_ms=50, payload=64, timeout=40)
        time.sleep(1.5)
        a1 = arl_snapshot('move-mid'); p1 = parse_arl(a1)
        bvm = bridge_view('move-mid')
        br_mid = parse_brctl(bvm['show'], bvm['showmacs'], bvm['showstp'], bvm['ifmacs'])
        br_mid['showstp'] = bvm['showstp']
        a7 = '00:e0:1a:5c:24:a7'; a6 = '00:e0:4c:68:00:20'
        res['arl_mid'] = compact_arl(p1)
        res['brctl_mid_entries'] = br_mid['entries']
        res['a7_in_arl_mid'] = a7 in p1.get('entries', {})
        res['a7_vport_mid'] = p1.get('entries', {}).get(a7, {}).get('vport')
        res['a6_in_arl_mid'] = a6 in p1.get('entries', {})
        res['a6_vport_mid'] = p1.get('entries', {}).get(a6, {}).get('vport')
        res['dmesg_mid'] = sh("dmesg | grep -Ei 'arl_learn|moved|skip same_vport|bridge_fdb|fdb' | tail -60", 25, 'p222-move-dmesg-mid')
        res['dmesg_mid_raw'] = dmesg_filter('arl_learn|moved|skip same_vport|bridge_fdb|fdb', 'move-mid')
    finally:
        out2, rc2 = ps_file(MOVE_PS, ['-Action', 'restore', '-A', str(A), '-B', str(B)], timeout=90, tag='p222-move-restore')
        res['restore_out'] = out2; res['restore_rc'] = rc2
        res['restore_verified'] = ('P222_MOVE_VERIFY_OK' in out2)
        time.sleep(2)
        res['host_macs_post'] = ps_cmd("(Get-NetAdapter -InterfaceIndex 20,12 | ForEach-Object { $_.ifIndex.ToString()+'='+$_.MacAddress }) -join ';'", 20).strip()
        res['backup_after_restore'] = ps_cmd("Test-Path 'C:\\temp\\m8-e3\\p222-move-backup-20-12.txt'", 15).strip()
        for idx in (12, 20):
            run_udp('move-post-%d' % idx, idx, IFS[idx][1], 20, BOARD_MAC, BOARD_IP, packets=2, interval_ms=50, payload=64, timeout=40)
        time.sleep(1.5)
        a2 = arl_snapshot('move-restored'); p2 = parse_arl(a2)
        res['arl_restored'] = compact_arl(p2)
        res['dmesg_restored'] = sh("dmesg | grep -Ei 'arl_learn|moved|skip same_vport|bridge_fdb|fdb' | tail -50", 25, 'p222-move-dmesg-restored')
        t = ps_cmd("ping.exe -n 2 -w 1000 -S 192.168.1.100 192.168.1.77", 15)
        res['hostping_after_restore'] = {'ok': bool(('TTL=' in t) and (('(0%' in t) or ('丢失 = 0' in t))), 'raw': t[-400:]}
        res['status_after'] = ps_file(MOVE_PS, ['-Action', 'status', '-A', str(A), '-B', str(B)], timeout=60, tag='p222-move-status1')[0]
    save('p222-station-move-result', json.dumps(res, indent=2))
    note('MOVE rc=%s done=%s mid=%s restore_rc=%s verified=%s post=%s' % (
        rc, res.get('move_done'), res.get('host_macs_mid'), res.get('restore_rc'), res.get('restore_verified'), res.get('host_macs_post')))
    return res


def count_macs(text):
    return set(m.lower() for m in re.findall(r'(?i)\b([0-9a-f]{2}(?::[0-9a-f]{2}){5})\b', text))


def aging_test(timeout=480, interval=20):
    res = {'start': time.time(), 'snapshots': [], 'timeout': timeout, 'interval': interval}
    a0 = arl_snapshot('aging-0'); p0 = parse_arl(a0)
    bv0 = bridge_view('aging0')
    show0 = bv0['show']; macs0 = bv0['showmacs']
    br0 = parse_brctl(show0, macs0, bv0['showstp'], bv0['ifmacs'])
    cur_hosts = [IFS[i][2].replace('-', ':').lower() for i in (12, 14, 20, 27)]
    cand = sorted(m for m in p0.get('entries', {}) if m not in cur_hosts)
    # prefer a known host MAC that is currently learned; after station_move restore A6 should exist
    preferred = ['00:e0:1a:5c:24:a6', '00:e0:4c:68:0d:d4', '00:e0:4c:68:00:20', '00:16:31:f0:79:8d']
    target = next((m for m in preferred if m in p0.get('entries', {})), None) or (cand[0] if cand else preferred[0])
    res['host_macs'] = cur_hosts
    res['target'] = target
    res['candidates_nonhost'] = cand
    res['target_in_arl_before'] = target in p0.get('entries', {})
    res['target_in_bridge_before'] = target in br0['entries']
    res['arl0'] = compact_arl(p0)
    res['brctl0_entries'] = br0['entries']
    res['age0'] = {k: p0.get(k) for k in ('age_ticks', 'age_kept', 'age_removed', 'age_errors', 'arl_age_sec')}
    res['bridge_before_raw'] = macs0
    t0 = time.time()
    removed_at = None
    last_el = 0
    while time.time() - t0 < timeout:
        time.sleep(interval)
        el = round(time.time() - t0, 1); last_el = el
        a = arl_snapshot('aging-%d' % int(el)); p = parse_arl(a)
        macs = sh("brctl showmacs br-lan 2>&1", 15, 'p222-aging-br-macs-%d' % int(el))
        bve = bridge_view('aging-%d' % int(el))
        br = parse_brctl(bve['show'], macs, bve['showstp'], bve['ifmacs'])
        dm = sh("dmesg | grep -Ei 'arl_age|removed|bridge_fdb|fdb.*del|aging' | tail -20", 15, 'p222-aging-dmesg-%d' % int(el))
        ent = {
            't': el,
            'entries': sorted(p.get('entries', {}).keys()),
            'target_in_arl': target in p.get('entries', {}),
            'target_in_bridge': target in br['entries'],
            'age': {k: p.get(k) for k in ('age_ticks', 'age_kept', 'age_removed', 'age_errors', 'arl_age_sec')},
            'dmesg': dm[-1200:],
        }
        res['snapshots'].append(ent)
        res['last'] = ent
        note('AGING t=%ss arl_n=%d target_arl=%s target_br=%s age_removed=%s' % (
            el, len(ent['entries']), ent['target_in_arl'], ent['target_in_bridge'], ent['age'].get('age_removed')))
        if res['target_in_arl_before'] and (not ent['target_in_arl']) and removed_at is None:
            removed_at = el; res['removed_at'] = el
        if removed_at is not None:
            if not ent['target_in_bridge'] or (el - removed_at) >= 2 * interval:
                break
        elif (not res['target_in_arl_before']) and p.get('age_removed', 0) > p0.get('age_removed', 0):
            break
    res['elapsed'] = round(time.time() - t0, 1)
    res['removed_seen'] = bool(res.get('removed_at') or (res.get('last', {}).get('age', {}).get('age_removed', 0) > res['age0'].get('age_removed', 0)))
    res['bridge_deleted'] = (not res.get('last', {}).get('target_in_bridge', True)) if res['target_in_bridge_before'] else None
    res['arl_last'] = compact_arl(parse_arl(arl_snapshot('aging-last')))
    res['brctl_last'] = sh("brctl showmacs br-lan 2>&1", 15, 'p222-aging-br-last')
    res['relearn'] = learn_hosts('aging-relearn')
    res['dmesg_relearn'] = sh("dmesg | grep -Ei 'arl_age|removed|learned|bridge_fdb|fdb' | tail -40", 20, 'p222-aging-dmesg-relearn')
    save('p222-aging-result', json.dumps(res, indent=2))
    note('AGING_DONE removed_seen=%s removed_at=%s bridge_deleted=%s elapsed=%s' % (
        res['removed_seen'], res.get('removed_at'), res['bridge_deleted'], res['elapsed']))
    return res


def postcheck(tag='postcheck'):
    cmds = {
        'id': 'uname -r; cat /proc/cmdline; uptime',
        'lsmod': "lsmod | grep -E 'xrdp|m3|br_|bridge' || true",
        'oops': "dmesg | grep -Ei 'Oops|BUG:|WARNING:|Call Trace|lockdep|Kernel panic' | tail -40; echo ===COUNT; dmesg | grep -Ec 'Oops|BUG:' || true",
        'marker': "dmesg | grep -Ei 'm3-.*loaded|p224.*loaded|p224s.*loaded|xrdp_m3.*loaded' | head -3",
        'irq': "grep -E '^[[:space:]]*(36|39|40|52|53|54):' /proc/interrupts",
        'dev': "grep -E 'm3lan0|m3lan1|m3lan4|m3sfp0|br-lan|wl0|wl1|wl2' /proc/net/dev",
        'br': "brctl show 2>&1; echo ===SHOWMACS; brctl showmacs br-lan 2>&1 | head -60",
        'arl': "cat " + DBG + "/arl_dump 2>&1",
        'm2fc': "dd if=" + DBG + "/m2_fc bs=32768 count=1 2>/dev/null | grep -E 'm2_fc cfg|m2_reason full' | head -5",
        'mmc': "grep -i mmc /proc/mounts; grep -i mmcblk /proc/cmdline; echo ===DEV; ls /dev/mmcblk* 2>&1 | head",
        'dmesg_tail': "dmesg | tail -30",
    }
    out = {}
    for k, c in cmds.items():
        t = sh(c, 40, 'p222-%s-%s' % (tag, k))
        out[k] = t
        note('POST[%s]: %s' % (k, ' | '.join(p220.clean(t))[:700]))
    save('p222-' + tag + '-all', json.dumps(out, indent=2))
    return out


def ha_off(tag='haoff'):
    out = {}
    r = subprocess.run(['python3', HAP, 'off'], capture_output=True, text=True)
    out['off'] = (r.stdout or '') + (r.stderr or '')
    time.sleep(2)
    s = subprocess.run(['python3', HAP, 'status'], capture_output=True, text=True)
    out['status'] = (s.stdout or '') + (s.stderr or '')
    for k, pat in (('V', r'V=(\d+)'), ('W', r'W=(\d+)'), ('mA', r'mA=(\d+)')):
        m = re.search(pat, out['status'])
        out[k] = int(m.group(1)) if m else None
    ping = ps_cmd("ping.exe -n 2 -w 1000 192.168.1.77", 15)
    out['ping_ok'] = bool(('TTL=' in ping) or ('(0%' in ping) or ('0%' in ping and '丢失 = 0' in ping))
    out['ping_raw'] = ping[-800:]
    try:
        with open('/mnt/c/temp/serial.log', errors='replace') as f:
            out['serial_tail'] = f.read()[-2500:]
    except Exception as e:
        out['serial_tail'] = str(e)
    save('p222-%s-result' % tag, json.dumps(out, indent=2))
    save('p222-%s' % tag, 'OFF:\n' + out['off'] + '\nSTATUS:\n' + out['status'] + '\nPING_OK=' + str(out['ping_ok']) + '\n')
    note('HA[%s] V=%s W=%s mA=%s ping_ok=%s' % (tag, out['V'], out['W'], out['mA'], out['ping_ok']))
    return out


def do_boot(tag, elf, dtb, ifindex='20', set_port='1'):
    env = dict(os.environ, TAG=tag, ELF=elf, DTB=dtb, IFINDEX=ifindex, SET_PORT=set_port)
    r = subprocess.run(['python3', P125], env=env, capture_output=True, text=True, timeout=600)
    out = (r.stdout or '') + (r.stderr or '')
    save('p222-boot-' + tag, out)
    note('BOOT[' + tag + '] rc=' + str(r.returncode) + ': ' + out[-1500:])
    return r.returncode, out


def preflight(tag, elf, dtb, expect_elf_md5='', expect_dtb_md5=''):
    import hashlib
    if not elf:
        elf = 'k618%s.elf' % tag
    if not dtb:
        dtb = 'k618%s.dtb' % tag
    res = {'tag': tag, 'elf': elf, 'dtb': dtb}
    for label, name, exp in (('elf', elf, expect_elf_md5), ('dtb', dtb, expect_dtb_md5)):
        p = os.path.join(TFT, name)
        e = os.path.exists(p)
        md5 = hashlib.md5(open(p, 'rb').read()).hexdigest() if e else None
        res[label] = {'path': p, 'exists': e, 'md5': md5, 'expect': exp, 'match': (md5 == exp.lower()) if (e and exp) else None}
    res['host'] = host_baseline('p222-preflight-host')
    res['host_adapters'] = {str(i): adapter_stats(i) for i in IFS}
    res['ha_status'] = subprocess.run(['python3', HAP, 'status'], capture_output=True, text=True).stdout
    res['scripts'] = {n: os.path.exists('/mnt/c/temp/m8-e3/' + n) for n in ('p222_udp.ps1', 'p222_move.ps1')}
    res['p125_exists'] = os.path.exists(P125)
    save('p222-preflight', json.dumps(res, indent=2))
    note(json.dumps(res, indent=2)[:3000])
    return res


def sfp_test(tag='sfp'):
    out = {}
    setup = sfp_setup('sfptest', expect=True)
    out['setup_summary'] = {k: setup.get(k) for k in ('carrier', 'master', 'brport_state', 'host_if27_up', 'members', 'iso', 'ok', 'ok_members', 'ok_iso0', 'ok_master')}
    out['learn'] = learn_hosts('sfp')
    for idx in (20, 27):
        if idx == 27:
            wait_host_up(27, 10)
        t = ps_cmd("ping.exe -n 3 -w 1500 -S %s 192.168.1.77" % IFS[idx][1], 20)
        out['hostping_board_%d' % idx] = {
            'ok': bool(('TTL=' in t) and (('(0%' in t) or ('丢失 = 0' in t))), 'raw': t[-500:]}
    out['boardping_if27'] = sh("ping -c 2 -W 2 192.168.1.101", 15, 'p222-sfp-boardping-27')
    out['boardping_if20'] = sh("ping -c 2 -W 2 192.168.1.100", 15, 'p222-sfp-boardping-20')
    out['arp'] = sh("cat /proc/net/arp 2>&1", 10, 'p222-sfp-arp')
    out['pair_27_20'] = pair_bench('sfp-27-20', 27, 20, duration=8, sample_s=5, bidir=False)
    out['pair_20_27'] = pair_bench('sfp-20-27', 20, 27, duration=8, sample_s=5, bidir=False)
    a = arl_snapshot('sfp-post'); p = parse_arl(a)
    out['arl_post'] = compact_arl(p)
    out['dmesg'] = dmesg_filter('arl|bridge|fdb|sfp|skip|poll', 'sfp-post')
    out['hygiene'] = dmesg_hygiene('sfp')
    save('p222-sfp-result', json.dumps(out, indent=2))
    note('SFP_DONE ok_setup=%s pair27-20=%s pair20-27=%s' % (
        setup.get('ok'),
        (out['pair_27_20'].get('sample') or {}).get('cpu_delta'),
        (out['pair_20_27'].get('sample') or {}).get('cpu_delta')))
    return out


def run_default(tag, phases, expect_sfp_bridge=True, aging_timeout=480):
    out = {'tag': tag, 'phases': phases, 'expect_sfp_bridge': expect_sfp_bridge, 'started': time.time()}
    sync_scripts()
    if 'boot' in phases:
        out['bootcheck'] = board_bootcheck('bootcheck')
        out['hygiene_boot'] = dmesg_hygiene('boot')
        out['sfp_setup'] = sfp_setup('sfpsetup', expect=expect_sfp_bridge)
        out['host_baseline'] = host_baseline('host-postboot')
    if 'mgmt' in phases:
        out['management'] = board_ping_hosts('mgmt')
    if any(x in phases for x in ('perf', 'mcbc', 'unknown', 'sfp')):
        out['learn'] = learn_hosts('boot')
    if 'perf' in phases:
        out['pairs'] = {}
        # p224 default: bridge_lan_only=1 => if12/if20 (vport5/vport2) are the hardware LAN pairs;
        # if14/if20 (vport1/WAN) is expected to fall back to CPU (record only). For p224l (lan_only=0),
        # if14/if20 should become HW direct; the same measurements distinguish the A/B.
        plans = [
            ('if12-if20', 12, 20, 12, 6, False),
            ('if20-if12', 20, 12, 12, 6, False),
            ('bidir-12-20', 12, 20, 20, 8, True),
            ('if14-if20', 14, 20, 12, 6, False),
            ('bidir-14-20', 14, 20, 20, 8, True),
        ]
        for name, si, di, dur, ss, bi in plans:
            out['pairs'][name] = pair_bench(name, si, di, duration=dur, sample_s=ss, bidir=bi)
            save('p222-pairs-result', json.dumps(out['pairs'], indent=2))
        out['hygiene_perf'] = dmesg_hygiene('perf')
        save('p222-pairs-result', json.dumps(out['pairs'], indent=2))
    if 'mcbc' in phases:
        out['mc_bc'] = mc_bc_test()
    if 'unknown' in phases:
        out['unknown'] = unknown_da_test()
    if 'sfp' in phases:
        out['sfp'] = sfp_test()
    if 'fdb' in phases:
        out['fdb'] = fdb_test()
    if 'move' in phases:
        out['station_move'] = station_move_test()
    if 'aging' in phases:
        out['aging'] = aging_test(timeout=aging_timeout)
    out['postcheck'] = postcheck('postcheck')
    out['hygiene_post'] = dmesg_hygiene('post')
    if 'haoff' in phases:
        out['ha_off'] = ha_off('haoff')
    out['finished'] = time.time()
    save('p222-run-' + tag, json.dumps(out, indent=2))
    return out


def run_fallback(tag, phases, aging_timeout=480):
    return run_default(tag, phases, expect_sfp_bridge=False, aging_timeout=aging_timeout)


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest='mode', required=True)
    p = sub.add_parser('preflight')
    p.add_argument('--tag', default='p224')
    p.add_argument('--elf', default='')
    p.add_argument('--dtb', default='')
    p.add_argument('--expect-elf-md5', default='')
    p.add_argument('--expect-dtb-md5', default='')
    p = sub.add_parser('boot')
    p.add_argument('--tag', default='p224')
    p.add_argument('--elf', default='')
    p.add_argument('--dtb', default='')
    p.add_argument('--ifindex', default='20')
    p.add_argument('--set-port', default='1')
    p = sub.add_parser('run')
    p.add_argument('--tag', default='p224')
    p.add_argument('--phase', default='default', choices=['default', 'sfp', 'fallback'])
    p.add_argument('--phases', default='')
    p.add_argument('--aging-timeout', type=int, default=480)
    p = sub.add_parser('postcheck')
    p.add_argument('--tag', default='p224')
    p = sub.add_parser('ha-off')
    p.add_argument('--tag', default='p224')
    args = ap.parse_args()
    if args.mode == 'preflight':
        if not args.elf:
            args.elf = 'k618%s.elf' % args.tag
        if not args.dtb:
            args.dtb = 'k618%s.dtb' % args.tag
        preflight(args.tag, args.elf, args.dtb, args.expect_elf_md5, args.expect_dtb_md5)
    elif args.mode == 'boot':
        sync_scripts()
        if not args.elf:
            args.elf = 'k618%s.elf' % args.tag
        if not args.dtb:
            args.dtb = 'k618%s.dtb' % args.tag
        rc, _ = do_boot(args.tag, args.elf, args.dtb, args.ifindex, args.set_port)
        sys.exit(rc)
    elif args.mode == 'postcheck':
        postcheck(args.tag)
    elif args.mode == 'ha-off':
        ha_off(args.tag)
    elif args.mode == 'run':
        sync_scripts()
        p220.init_echo_off()
        if args.phase == 'fallback':
            phases = ([x.strip() for x in args.phases.split(',') if x.strip()] if args.phases else
                      ['boot', 'mgmt', 'perf', 'mcbc', 'unknown', 'sfp', 'fdb', 'postcheck', 'haoff'])
            out = run_fallback(args.tag, phases, aging_timeout=args.aging_timeout)
        else:
            if args.phases:
                phases = [x.strip() for x in args.phases.split(',') if x.strip()]
            elif args.phase == 'sfp':
                phases = ['boot', 'sfp', 'fdb', 'postcheck', 'haoff']
            else:
                phases = ['boot', 'mgmt', 'perf', 'mcbc', 'unknown', 'sfp', 'fdb', 'move', 'aging', 'postcheck', 'haoff']
            out = run_default(args.tag, phases, expect_sfp_bridge=(args.phase != 'fallback'), aging_timeout=args.aging_timeout)
        note('DONE ' + args.mode + ' ' + args.tag)


if __name__ == '__main__':
    main()
