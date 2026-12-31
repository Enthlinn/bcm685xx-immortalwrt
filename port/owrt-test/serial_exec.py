#!/usr/bin/env python3
"""Run shell commands on the board serial console and capture their output."""
import os, sys, time, argparse
LOG = '/mnt/c/temp/serial.log'
IN = '/mnt/c/temp/serial.in'

def read_from(pos):
    try:
        with open(LOG, 'rb') as f:
            f.seek(pos)
            return f.read()
    except FileNotFoundError:
        return b''

def send(data):
    with open(IN, 'wb') as f:
        f.write(data)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--timeout', type=int, default=30)
    ap.add_argument('--out', default=None)
    ap.add_argument('cmds', nargs='*')
    args = ap.parse_args()
    cmds = args.cmds if args.cmds else [l.rstrip('\n') for l in sys.stdin if l.strip()]
    pos = os.path.getsize(LOG) if os.path.exists(LOG) else 0
    begin = b'__BGW_BEGIN__'; end = b'__BGW_END__'
    send(b'\recho __BGW_BEGIN__\r'); time.sleep(0.5)
    for c in cmds:
        send(c.encode() + b'\r'); time.sleep(0.35)
    send(b'echo __BGW_END__\r')
    deadline = time.time() + args.timeout
    data = b''
    while time.time() < deadline:
        time.sleep(0.25)
        data = read_from(pos)
        if b'\r\n' + end + b'\r\n' in data.split(b'\r\n' + begin + b'\r\n', 1)[-1] if (b'\r\n' + begin + b'\r\n') in data else False:
            break
    text = data.decode('utf-8', 'replace')
    if args.out:
        open(args.out, 'w').write(text)
    sys.stdout.write(text)
    if begin not in data or end not in data:
        sys.exit(2)

if __name__ == '__main__':
    main()
