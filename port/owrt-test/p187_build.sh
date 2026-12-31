#!/bin/bash
# M8 P3 (m8l1w4) build/deploy script: k618p187.elf from k618p186.elf overlay.
#   + etc/modules.d/60-xrdp-m3            (autoload bcm_lport_phys + xrdp_m3_probe P2 params)
#   ~ etc/board.d/02_network              (br-lan = m3lan1 m3lan4, 192.168.1.77/24)
#   + etc/uci-defaults/99-xrdp-m3-br-mac  (pin br-lan MAC to port1 7d:3c)
# DTB: k618p187.dtb = k618p186.dtb (= k618p182.dtb, sha256 910816d4...)
# Usage: ./p187_build.sh [--dry-run]
set -euo pipefail

WS=/home/enthlinn/BGW320
OT=$WS/port/owrt-test
TAG=p187
cd "$OT"

if [ "${1:-}" = "--dry-run" ]; then
	python3 p187_build.py --dry-run
	exit 0
fi

python3 p187_build.py
md5sum k618$TAG.elf k618$TAG.dtb
sha256sum k618$TAG.elf k618$TAG.dtb

# Deploy to both TFTP roots (Windows WSL-side tftproot + router /tmp/tftp).
cp -f k618$TAG.elf k618$TAG.dtb /mnt/c/tftproot/
echo "staged /mnt/c/tftproot:"
md5sum /mnt/c/tftproot/k618$TAG.elf /mnt/c/tftproot/k618$TAG.dtb

if ping -c1 -W2 192.168.6.2 >/dev/null 2>&1; then
	scp -q k618$TAG.elf k618$TAG.dtb root@192.168.6.2:/tmp/tftp/
	echo "staged router /tmp/tftp:"
	ssh root@192.168.6.2 "md5sum /tmp/tftp/k618$TAG.elf /tmp/tftp/k618$TAG.dtb"
else
	echo "WARN: router 192.168.6.2 not reachable; router /tmp/tftp NOT updated" >&2
fi
