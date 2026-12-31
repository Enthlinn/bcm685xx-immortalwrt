#!/usr/bin/env python3
"""p187 throughput runner: Windows USB5G (if12 192.168.1.104) <-> board m3lan4 (port4).
Usage: p187_perf.py <secs> [tx|rx|both]
 tx  = board -> Windows (dd | nc, Windows recv listener)  => board port4 TX
 rx  = Windows -> board (Windows send listener, board nc > /dev/null) => board port4 RX
"""
import os, sys, time, subprocess

IN = '/mnt/c/temp/serial.log'
OUT = '/mnt/c/temp/serial.in'
PS = '/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe'
LOG = '/tmp/p187_console.log'


def send(b):
    if isinstance(b, str):
        b = b.encode()
    with open(OUT + '.tmp', 'wb') as f:
        f.write(b)
    os.replace(OUT + '.tmp', OUT)


def sh(cmd, wait=8.0, quiet=False, prompt=True):
    try:
        pos = os.path.getsize(IN)
    except FileNotFoundError:
        pos = 0
    send(cmd + '\r')
    t0 = time.time()
    out = b''
    while time.time() - t0 < wait:
        time.sleep(0.1)
        try:
            sz = os.path.getsize(IN)
            if sz < pos:
                pos = 0
            with open(IN, 'rb') as f:
                f.seek(pos)
                out = f.read()
        except FileNotFoundError:
            pass
        if prompt and out.rstrip().endswith(b'#') and (b'\nroot@ImmortalWrt:~#' in out or b'root@ImmortalWrt:~#' in out[:200]):
            break
    s = out.decode('utf-8', 'replace').replace('\r', '')
    with open(LOG, 'a') as o:
        o.write('\n===== CMD: ' + cmd + '\n' + s + '\n')
    if not quiet:
        print(s, end='' if s.endswith('\n') else '\n', flush=True)
    return s


def board_run(cmd, wait=90.0, marker=None):
    try:
        pos = os.path.getsize(IN)
    except FileNotFoundError:
        pos = 0
    send(cmd + '\r')
    t0 = time.time()
    out = b''
    while time.time() - t0 < wait:
        time.sleep(0.25)
        try:
            sz = os.path.getsize(IN)
            if sz < pos:
                pos = 0
            with open(IN, 'rb') as f:
                f.seek(pos)
                out = f.read()
        except FileNotFoundError:
            pass
        t = out.decode('utf-8', 'replace')
        if t.rstrip().endswith('#') and '\nroot@ImmortalWrt:~#' in t:
            time.sleep(0.4)
            break
    s = out.decode('utf-8', 'replace').replace('\r', '')
    with open(LOG, 'a') as o:
        o.write('\n===== BOARDCMD: ' + cmd + '\n' + s + '\n')
    print(s[-800:], flush=True)
    return s


def dev_stats():
    s = sh("cat /proc/net/dev | grep -E 'm3lan|br-lan|wl0'", wait=6, quiet=True)
    d = {}
    for line in s.splitlines():
        line = line.strip()
        if ':' not in line:
            continue
        name, rest = line.split(':', 1)
        f = rest.split()
        if len(f) >= 12:
            d[name.strip()] = {
                'rx_bytes': int(f[0]), 'rx_pkts': int(f[1]), 'rx_errs': int(f[2]), 'rx_drop': int(f[3]),
                'tx_bytes': int(f[8]), 'tx_pkts': int(f[9]), 'tx_errs': int(f[10]), 'tx_drop': int(f[11]),
            }
    return d


def cpu_stats():
    s = sh("cat /proc/stat | grep '^cpu '", wait=6, quiet=True)
    for l in s.splitlines():
        l = l.strip()
        if l.startswith('cpu '):
            p = l.split()[1:]
            return [int(x) for x in p[:8]]
    return None


def win_script(name, secs, port):
    return [PS, '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', 'C:\\temp\\' + name,
            '-Secs', str(secs), '-Port', str(port)]


def main():
    secs = int(sys.argv[1]) if len(sys.argv) > 1 else 60
    mode = sys.argv[2] if len(sys.argv) > 2 else 'both'

    print('=== baseline ===')
    d0 = dev_stats()
    print('m3lan4', d0.get('m3lan4'))
    print('m3lan1', d0.get('m3lan1'))

    if mode in ('tx', 'both'):
        print('\n=== TEST TX: board -> Windows USB5G (port4 TX) ===')
        w = subprocess.Popen(win_script('win_recv.ps1', secs, 9004), stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True)
        time.sleep(2.0)
        dpre = dev_stats(); cpre = cpu_stats()
        t0 = time.time()
        board_run("dd if=/dev/zero bs=65536 2>/dev/null | nc 192.168.1.104 9004; echo TXTEST_DONE",
                  wait=secs + 40, marker='TXTEST_DONE')
        dpost = dev_stats(); cpost = cpu_stats(); el = time.time() - t0
        try:
            wout = w.communicate(timeout=secs + 30)[0]
        except subprocess.TimeoutExpired:
            w.kill(); wout = w.communicate()[0] + '\n(WIN TIMEOUT)'
        print('WIN_OUT:', wout.strip())
        txb = dpost['m3lan4']['tx_bytes'] - dpre['m3lan4']['tx_bytes']
        txp = dpost['m3lan4']['tx_pkts'] - dpre['m3lan4']['tx_pkts']
        print(f'BOARD m3lan4 TX delta: bytes={txb} pkts={txp} elapsed={el:.1f}s -> {txb*8/el/1e6:.1f} Mbps')
        if cpre and cpost:
            dtot = sum(cpost) - sum(cpre)
            busy = dtot - (cpost[3] - cpre[3])
            print('BOARD cpu busy %.1f%% (usr %d sys %d softirq %d idle %d over %d ticks)' % (
                100.0 * busy / max(1, dtot), cpost[0] - cpre[0], cpost[2] - cpre[2],
                cpost[6] - cpre[6], cpost[3] - cpre[3], dtot))

    if mode in ('rx', 'both'):
        print('\n=== TEST RX: Windows USB5G -> board (port4 RX) ===')
        w = subprocess.Popen(win_script('win_send.ps1', secs, 9003), stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True)
        time.sleep(2.0)
        dpre = dev_stats(); cpre = cpu_stats()
        t0 = time.time()
        board_run(f"sleep {secs} | nc 192.168.1.104 9003 > /dev/null; echo RXTEST_DONE",
                  wait=secs + 40, marker='RXTEST_DONE')
        dpost = dev_stats(); cpost = cpu_stats(); el = time.time() - t0
        try:
            wout = w.communicate(timeout=secs + 30)[0]
        except subprocess.TimeoutExpired:
            w.kill(); wout = w.communicate()[0] + '\n(WIN TIMEOUT)'
        print('WIN_OUT:', wout.strip())
        rxb = dpost['m3lan4']['rx_bytes'] - dpre['m3lan4']['rx_bytes']
        rxp = dpost['m3lan4']['rx_pkts'] - dpre['m3lan4']['rx_pkts']
        print(f'BOARD m3lan4 RX delta: bytes={rxb} pkts={rxp} elapsed={el:.1f}s -> {rxb*8/el/1e6:.1f} Mbps')
        if cpre and cpost:
            dtot = sum(cpost) - sum(cpre)
            busy = dtot - (cpost[3] - cpre[3])
            print('BOARD cpu busy %.1f%% (usr %d sys %d softirq %d idle %d over %d ticks)' % (
                100.0 * busy / max(1, dtot), cpost[0] - cpre[0], cpost[2] - cpre[2],
                cpost[6] - cpre[6], cpost[3] - cpre[3], dtot))


if __name__ == '__main__':
    main()
