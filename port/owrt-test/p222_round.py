#!/usr/bin/env python3
"""p222 board test harness (route C: L2 ARL hardware forwarding).

Modes:
  preflight                         host/artifact check only (no board access)
  boot --tag p222 --elf ... --dtb ...   cold boot via p125_boot.py
  run --tag p222 --phase default    functional/performance/sync/aging tests
  run --tag p222c0 --phase fallback fallback (arl_learn=0) comparison
  ha-off --tag p222                 guarded HA off + W/mA/V + board ping
  postcheck --tag p222              final board postcheck

Board is assumed already booted for 'run'; serial is via /mnt/c/temp/serial.log.
Only uses existing scripts p222_udp.ps1 / p222_move.ps1 / p125_boot.py / hap.py.
"""
import argparse, importlib.util, json, os, re, subprocess, sys, time

_ARGV = list(sys.argv)
BASE = '/home/enthlinn/BGW320/port/owrt-test/p220_variant.py'
spec = importlib.util.spec_from_file_location('p220v', BASE)
p220 = importlib.util.module_from_spec(spec)
sys.argv = ['p222', 'f']
spec.loader.exec_module(p220)
sys.argv = _ARGV
p220.PREFIX = 'p222'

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
    if not name.startswith('p222-'):
        name = 'p222-' + name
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
           "\"rxB=$($s.ReceivedBytes) rxP=$($s.ReceivedPackets) txB=$($s.SentBytes) txP=$($s.SentPackets) "
           "rxUni=$($s.ReceivedUnicastPackets)\"" % idx)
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
        if name not in ('m3lan0', 'm3lan1', 'm3lan4', 'm3sfp0', 'br-lan', 'wl0', 'wl2'):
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
        'loaded': "dmesg | grep -E 'm3-.*p222|p222 loaded|p222c0|dp3b loaded|xrdp_m3.*loaded' | tail -20",
        'params': "for f in /sys/module/xrdp_m3_probe/parameters/*; do echo $f=$(cat $f 2>/dev/null); done",
        'dbglist': "ls " + DBG + " 2>&1",
        'loaded_full': "dmesg | grep -Ei 'm3-|xrdp_m3.*loaded|p222 loaded|bridge_fdb|arl_learn' | head -60",
        'dmesg_head': "dmesg | grep -E 'xrdp_m3|m2|m3lan|m3sfp|arl|bridge|TSO|MCA' | head -120",
        'links': "ip link show 2>&1; echo ===ADDR; ip -4 addr show 2>&1",
        'br': "brctl show 2>&1; echo ===SHOWMACS; brctl showmacs br-lan 2>&1 | head -80",
        'wl': "iw dev 2>&1; echo ===WIFI; wifi status 2>&1 | head -50; echo ===HOSTAPD; pgrep -a hostapd 2>&1",
        'tools': "for x in bridge brctl ip iw wget nc ping ssh dropbear; do command -v $x || echo NO_$x; done",
        'arl': "cat " + DBG + "/arl_dump 2>&1",
        'm1bridge': "cat " + DBG + "/m1_bridge 2>&1 | head -60",
        'm2fc': "dd if=" + DBG + "/m2_fc bs=32768 count=1 2>/dev/null",
        'irq': "grep -E '^[[:space:]]*(36|39|40|52|53|54):' /proc/interrupts",
        'dev': "grep -E 'm3lan0|m3lan1|m3lan4|m3sfp0|br-lan|wl0|wl2' /proc/net/dev",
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
    res['host_stats_delta'] = {str(i): {k: ad_post[i].get(k, 0) - ad_pre[i].get(k, 0) for k in ('rxB', 'rxP', 'txB', 'txP')} for i in ad_pre}
    bed = parse_delta(b0['dev'], b1['dev'], list(b0['dev'].keys()))
    res['board_dev_delta_total'] = bed
    res['board_irq_delta_total'] = {k: b1['irq'].get(k, 0) - b0['irq'].get(k, 0) for k in ('36', '39', '40', '52', '53', '54')}
    res['board_cpu_delta_sample'] = res.get('sample', {}).get('cpu_delta')
    save('p222-' + name + '-result', json.dumps(res, indent=2))
    return res


def board_ping_hosts(tag='mgmt'):
    res = {}
    for idx in (14, 20, 12, 27):
        ip = IFS[idx][1]
        t = sh("ping -c 3 -W 2 %s" % ip, 15, 'p222-%s-boardping-%d' % (tag, idx))
        ok = bool(re.search(r'0% packet loss|0% loss', t))
        res[str(idx)] = {'ip': ip, 'ok': ok, 'raw': ' | '.join(p220.clean(t))[-500:]}
    # host -> board default-route ping (if20)
    t = ps_cmd("ping.exe -n 3 -w 1500 -S 192.168.1.100 192.168.1.77", 20)
    save('p222-%s-hostping-board' % tag, t)
    res['host_to_board'] = {'ok': ('0%' in t and '丢失 = 0' in t) or ('(0% loss)' in t), 'raw': t[-500:]}
    # SSH reachability: TCP 22 from if20 if route works
    t2 = ps_cmd("$c=New-Object System.Net.Sockets.TcpClient; try { $c.Client.Bind((New-Object System.Net.IPEndPoint([System.Net.IPAddress]::Parse('192.168.1.100'),0))); $c.Connect('192.168.1.77',22); 'SSH_TCP_OPEN' } catch { 'SSH_TCP_FAIL '+$_.Exception.Message } finally { $c.Close() }", 15)
    save('p222-%s-ssh' % tag, t2)
    res['ssh'] = t2.strip()[-300:]
    return res


def mc_bc_test():
    res = {}
    for name, kw in (('broadcast', {'broadcast': True}), ('multicast', {'multicast': True})):
        b0 = board_quick('m' + name + '-pre')
        r = run_udp('mc-' + name, 14, '192.168.1.171', 20, 'FF-FF-FF-FF-FF-FF' if name == 'broadcast' else '01-00-5E-01-01-01',
                    '192.168.1.255' if name == 'broadcast' else '239.1.1.1', packets=10, interval_ms=50, pktmon=True, **kw)
        time.sleep(1)
        b1 = board_quick('m' + name + '-post')
        res[name] = {'udp': r,
                     'dev_delta': parse_delta(b0['dev'], b1['dev'], list(b0['dev'].keys())),
                     'irq_delta': {k: b1['irq'].get(k, 0) - b0['irq'].get(k, 0) for k in ('36', '39', '40', '52', '53', '54')}}
    save('p222-mc-bc-result', json.dumps(res, indent=2))
    return res


def unknown_da_test():
    res = {}
    b0 = board_quick('unk-pre')
    a0 = arl_snapshot('unk-pre')
    # fresh locally-administered unicast MAC that should not be in ARL/FDB
    unk_mac = '02-00-00-00-00-99'
    unk_ip = '192.168.1.229'
    r1 = run_udp('unk-1', 14, '192.168.1.171', 20, unk_mac, unk_ip, packets=2, interval_ms=100, timeout=40)
    time.sleep(0.5)
    b1 = board_quick('unk-post1')
    a1 = arl_snapshot('unk-post1')
    dm1 = dmesg_filter('arl|bridge|fdb|unknown|flood', 'unk-post1')
    # known DA: after if20 has sourced frames (board ARP/ping), send from if14 to if20 MAC
    sh("ping -c 2 -W 2 192.168.1.100", 12, 'p222-unk-boardping-if20')
    b2 = board_quick('known-pre')
    r2 = run_udp('known-1', 14, '192.168.1.171', 20, IFS[20][2], '192.168.1.230', packets=5, interval_ms=100, pktmon=True, timeout=40)
    time.sleep(0.5)
    b3 = board_quick('known-post')
    res['unknown'] = {'udp': r1, 'dev_delta': parse_delta(b0['dev'], b1['dev'], list(b0['dev'].keys())),
                      'irq_delta': {k: b1['irq'].get(k, 0) - b0['irq'].get(k, 0) for k in ('36', '39', '40', '52', '53', '54')},
                      'arl_before': a0, 'arl_after': a1, 'dmesg': dm1}
    res['known_after_learn'] = {'udp': r2, 'dev_delta': parse_delta(b2['dev'], b3['dev'], list(b2['dev'].keys())),
                                'irq_delta': {k: b3['irq'].get(k, 0) - b2['irq'].get(k, 0) for k in ('36', '39', '40', '52', '53', '54')}}
    save('p222-unknown-bc-result', json.dumps(res, indent=2))
    return res


def station_move_test():
    res = {}
    st0, _ = ps_file(MOVE_PS, ['-Action', 'status'], tag='p222-move-status0')
    a0 = arl_snapshot('move-pre')
    d0 = sh("dmesg | grep -Ei 'arl_learn|moved|skip same_vport' | tail -30", 25, 'p222-move-dmesg-pre')
    out, rc = ps_file(MOVE_PS, ['-Action', 'move', '-A', '20', '-B', '27'], timeout=90, tag='p222-move-move')
    res['move_out'] = out; res['move_rc'] = rc
    try:
        time.sleep(3)
        # flush board neighbours and make both moved hosts source ARP replies so ARL sees them
        sh("ip neigh flush all 2>&1; ping -c 2 -W 2 192.168.1.100; ping -c 2 -W 2 192.168.1.101", 18, 'p222-move-retrigger')
        time.sleep(2)
        a1 = arl_snapshot('move-mid')
        d1 = sh("dmesg | grep -Ei 'arl_learn|moved|skip same_vport|bridge_fdb' | tail -60", 25, 'p222-move-dmesg-mid')
        # send a few frames from if14 to the moved MAC (now on if27) to observe path
        r = run_udp('move-check', 14, '192.168.1.171', 27, IFS[20][2], '192.168.1.230', packets=5, interval_ms=50, timeout=40)
        time.sleep(1)
        a2 = arl_snapshot('move-after')
        d2 = sh("dmesg | grep -Ei 'arl_learn|moved|skip same_vport' | tail -50", 25, 'p222-move-dmesg-after')
        res.update({'arl_pre': a0, 'dmesg_pre': d0, 'arl_mid': a1, 'dmesg_mid': d1, 'check_udp': r, 'arl_after': a2, 'dmesg_after': d2})
    finally:
        out2, rc2 = ps_file(MOVE_PS, ['-Action', 'restore'], timeout=90, tag='p222-move-restore')
        res['restore_out'] = out2; res['restore_rc'] = rc2
        time.sleep(3)
        sh("ip neigh flush all 2>&1; ping -c 2 -W 2 192.168.1.100; ping -c 2 -W 2 192.168.1.101", 18, 'p222-move-relearn')
        time.sleep(2)
        res['arl_restored'] = arl_snapshot('move-restored')
        res['dmesg_restored'] = sh("dmesg | grep -Ei 'arl_learn|moved|skip same_vport|bridge_fdb' | tail -50", 25, 'p222-move-dmesg-restored')
        st1, _ = ps_file(MOVE_PS, ['-Action', 'status'], tag='p222-move-status1')
        res['status_after'] = st1
    save('p222-station-move-result', json.dumps(res, indent=2))
    return res


def count_macs(text):
    return set(m.lower() for m in re.findall(r'(?i)\b([0-9a-f]{2}(?::[0-9a-f]{2}){5})\b', text))


def aging_test(timeout=720, interval=30):
    res = {'start': time.time(), 'snapshots': [], 'timeout': timeout}
    sh("dmesg -c > /dev/null", 15, 'p222-aging-dmesg-clear')
    a0 = arl_snapshot('aging-0')
    m0 = count_macs(a0)
    res['macs0'] = sorted(m0)
    res['arl0'] = a0
    t0 = time.time()
    removed_seen = False
    while time.time() - t0 < timeout:
        time.sleep(interval)
        el = round(time.time() - t0, 1)
        a = arl_snapshot('aging-%d' % int(el))
        m = count_macs(a)
        dm = sh("dmesg | grep -Ei 'arl_age|removed|learned|aging' | tail -30", 25, 'p222-aging-dmesg-%d' % int(el))
        ent = {'t': el, 'macs': sorted(m), 'missing': sorted(m0 - m), 'dmesg': dm}
        res['snapshots'].append(ent)
        note('AGING t=%ss macs=%d missing=%s dmesg=%s' % (el, len(m), ent['missing'], ' | '.join(p220.clean(dm))[-300:]))
        if m0 and (len(m) < len(m0) or re.search(r'removed=[1-9]', dm)):
            removed_seen = True
            break
    res['removed_seen'] = removed_seen
    # trigger re-learn: ping board from if20 and send a frame from if12/if14
    sh("ping -c 2 -W 2 192.168.1.100; ping -c 2 -W 2 192.168.1.104", 12, 'p222-aging-retrigger-ping')
    run_udp('aging-relearn', 14, '192.168.1.171', 20, IFS[20][2], '192.168.1.231', packets=5, interval_ms=50, timeout=40)
    time.sleep(2)
    res['arl_relearn'] = arl_snapshot('aging-relearn-arl')
    res['dmesg_relearn'] = sh("dmesg | grep -Ei 'arl_age|removed|learned|aging' | tail -40", 25, 'p222-aging-dmesg-relearn')
    res['elapsed'] = round(time.time() - t0, 1)
    save('p222-aging-result', json.dumps(res, indent=2))
    return res


def postcheck(tag='postcheck'):
    cmds = {
        'id': 'uname -r; cat /proc/cmdline; uptime',
        'lsmod': "lsmod | grep -E 'xrdp|m3|br_|bridge' || true",
        'oops': "dmesg | grep -Ei 'Oops|BUG:|WARNING:|Call Trace|lockdep|Kernel panic' | tail -40; echo ===COUNT; dmesg | grep -Ec 'Oops|BUG:' || true",
        'irq': "grep -E '^[[:space:]]*(36|39|40|52|53|54):' /proc/interrupts",
        'dev': "grep -E 'm3lan0|m3lan1|m3lan4|m3sfp0|br-lan|wl0|wl2' /proc/net/dev",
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
    save('p222-' + tag, 'OFF:\n' + out['off'] + '\nSTATUS:\n' + out['status'])
    note('HA: ' + ' | '.join(out['status'].splitlines()))
    return out


def do_boot(tag, elf, dtb, ifindex='20', set_port='1'):
    env = dict(os.environ, TAG=tag, ELF=elf, DTB=dtb, IFINDEX=ifindex, SET_PORT=set_port)
    r = subprocess.run(['python3', P125], env=env, capture_output=True, text=True, timeout=600)
    out = (r.stdout or '') + (r.stderr or '')
    save('p222-boot-' + tag, out)
    note('BOOT[' + tag + '] rc=' + str(r.returncode) + ': ' + out[-1500:])
    return r.returncode, out


def preflight(tag, elf, dtb, expect_elf_md5, expect_dtb_md5):
    import hashlib
    res = {}
    for label, name, exp in (('elf', elf, expect_elf_md5), ('dtb', dtb, expect_dtb_md5)):
        p = os.path.join(TFT, name)
        e = os.path.exists(p)
        md5 = hashlib.md5(open(p, 'rb').read()).hexdigest() if e else None
        res[label] = {'path': p, 'exists': e, 'md5': md5, 'expect': exp, 'match': (md5 == exp.lower()) if (e and exp) else None}
    ps_cmd("$r=Get-NetRoute -DestinationPrefix '192.168.1.254/32' -ErrorAction SilentlyContinue | Where-Object {$_.InterfaceIndex -eq 20}; if(-not $r){ New-NetRoute -DestinationPrefix '192.168.1.254/32' -InterfaceIndex 20 -NextHop '0.0.0.0' -RouteMetric 1 -PolicyStore ActiveStore | Out-Null; 'ROUTE_ADDED' } else { 'ROUTE_OK' }", 30)
    res['host'] = host_baseline('p222-preflight-host')
    res['host_adapters'] = {str(i): adapter_stats(i) for i in IFS}
    res['ha_status'] = subprocess.run(['python3', HAP, 'status'], capture_output=True, text=True).stdout
    save('p222-preflight', json.dumps(res, indent=2))
    note(json.dumps(res, indent=2)[:3000])
    return res


def run_default(tag, phases):
    out = {'tag': tag, 'phases': phases, 'started': time.time()}
    if 'boot' in phases:
        out['bootcheck'] = board_bootcheck('bootcheck')
        out['host_baseline'] = host_baseline('host-postboot')
        # ensure m3sfp0 link up (p222 may already do it; harmless)
        sh("ip link set m3sfp0 up 2>&1; sleep 4; ip -br link show m3sfp0 2>&1; cat /sys/class/net/m3sfp0/carrier 2>&1", 20, 'p222-sfp-up')
        out['fdb_compare'] = {'brctl': sh("brctl show br-lan 2>&1; echo ===SHOWMACS; brctl showmacs br-lan 2>&1; echo ===BRIDGE_FDB; bridge fdb show 2>&1 | head -80", 30, 'p222-fdb'),
                              'arl': arl_snapshot('fdb-arl'),
                              'm1bridge': sh("cat " + DBG + "/m1_bridge 2>&1 | head -60", 25, 'p222-m1bridge')}
    if 'mgmt' in phases:
        out['management'] = board_ping_hosts('mgmt')
    if 'perf' in phases:
        # small single-direction checks + full bidirectional
        out['pairs'] = {}
        specs = [
            ('if14-if20', 14, 20), ('if12-if20', 12, 20), ('if14-if12', 14, 12),
            ('if20-if27', 20, 27), ('if27-if20', 27, 20),
            ('bidir-14-20', 14, 20),
        ]
        for name, s, d in specs:
            if name.startswith('bidir'):
                out['pairs'][name] = pair_bench(name, s, d, duration=20, sample_s=8, bidir=True)
            else:
                out['pairs'][name] = pair_bench(name, s, d, duration=15, sample_s=6, bidir=False)
        save('p222-pairs-result', json.dumps(out['pairs'], indent=2))
    if 'mcbc' in phases:
        out['mc_bc'] = mc_bc_test()
    if 'unknown' in phases:
        out['unknown'] = unknown_da_test()
    if 'move' in phases:
        out['station_move'] = station_move_test()
    if 'aging' in phases:
        out['aging'] = aging_test(timeout=out.get('aging_timeout', 720))
    out['postcheck'] = postcheck('postcheck')
    save('p222-run-' + tag, json.dumps(out, indent=2))
    return out


def run_fallback(tag):
    out = {'tag': tag, 'kind': 'fallback'}
    bc = board_bootcheck('fallback-bootcheck')
    out['bootcheck'] = bc
    out['host_baseline'] = host_baseline('host-fallback')
    sh("ip link set m3sfp0 up 2>&1; sleep 3", 15, 'p222-fallback-sfp')
    out['pairs'] = {}
    for name, s, d in (('if14-if20', 14, 20), ('bidir-14-20', 14, 20), ('if20-if27', 20, 27)):
        out['pairs'][name] = pair_bench(name, s, d, duration=15, sample_s=6, bidir=name.startswith('bidir'))
    out['management'] = board_ping_hosts('fallback-mgmt')
    out['postcheck'] = postcheck('fallback-postcheck')
    save('p222-run-' + tag, json.dumps(out, indent=2))
    return out


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest='mode', required=True)
    p = sub.add_parser('preflight')
    p.add_argument('--tag', default='p222')
    p.add_argument('--elf', default='k618p222.elf')
    p.add_argument('--dtb', default='k618p222.dtb')
    p.add_argument('--expect-elf-md5', default='')
    p.add_argument('--expect-dtb-md5', default='')
    p = sub.add_parser('boot')
    p.add_argument('--tag', default='p222')
    p.add_argument('--elf', default='k618p222.elf')
    p.add_argument('--dtb', default='k618p222.dtb')
    p.add_argument('--ifindex', default='20')
    p.add_argument('--set-port', default='1')
    p = sub.add_parser('run')
    p.add_argument('--tag', default='p222')
    p.add_argument('--phase', default='default')
    p.add_argument('--phases', default='boot,mgmt,perf,mcbc,unknown,move')
    p.add_argument('--aging-timeout', type=int, default=720)
    p = sub.add_parser('postcheck')
    p.add_argument('--tag', default='p222')
    p = sub.add_parser('ha-off')
    p.add_argument('--tag', default='p222')
    args = ap.parse_args()
    if args.mode == 'preflight':
        preflight(args.tag, args.elf, args.dtb, args.expect_elf_md5, args.expect_dtb_md5)
    elif args.mode == 'boot':
        rc, _ = do_boot(args.tag, args.elf, args.dtb, args.ifindex, args.set_port)
        sys.exit(rc)
    elif args.mode == 'postcheck':
        postcheck(args.tag)
    elif args.mode == 'ha-off':
        ha_off(args.tag)
    elif args.mode == 'run':
        p220.init_echo_off()
        if args.phase == 'fallback':
            out = run_fallback(args.tag)
        else:
            phases = [x.strip() for x in args.phases.split(',') if x.strip()]
            out = run_default(args.tag, phases)
        note('DONE ' + args.mode + ' ' + args.tag)


if __name__ == '__main__':
    main()
