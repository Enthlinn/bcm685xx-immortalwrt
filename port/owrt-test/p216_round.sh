#!/bin/bash
# Run one p216 H-phase variant round: HA off -> cold boot p216<V> -> variant test -> HA off.
# Usage: bash port/owrt-test/p216_round.sh <A|Q0c|Q1|Q2|SPD|P>
set -u
V=$1
cd /home/enthlinn/BGW320
LOG=port/owrt-test/logs
HAP=/home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py
mkdir -p "$LOG"
echo "[$(date +%T)] round $V start"
python3 "$HAP" off > "$LOG/p216-$V-haoff-pre.txt" 2>&1
python3 "$HAP" status >> "$LOG/p216-$V-haoff-pre.txt" 2>&1
echo "[$(date +%T)] ha off done; booting TAG=p216$V"
IFINDEX=20 SET_PORT=1 TAG="p216$V" timeout 310 python3 port/owrt-test/p125_boot.py > "$LOG/p216-$V-boot.out" 2>&1
BRC=$?
echo "[$(date +%T)] boot rc=$BRC; starting variant test"
grep -E 'booted|panic|CFE|ldt|Loading' "$LOG/p216-$V-boot.out" | tail -8
python3 port/owrt-test/p216_variant.py "$V" > "$LOG/p216-$V-run.txt" 2>&1
RC=$?
echo "[$(date +%T)] variant test rc=$RC; copying serial and HA off"
cp /mnt/c/temp/serial.log "/tmp/serial_p216$V.log" 2>/dev/null
cp /mnt/c/temp/serial.log "$LOG/board-p216$V-serial-tail.log" 2>/dev/null
python3 "$HAP" off > "$LOG/p216-$V-haoff.txt" 2>&1
python3 "$HAP" status >> "$LOG/p216-$V-haoff.txt" 2>&1
echo "[$(date +%T)] round $V done rc=$RC"
tail -40 "$LOG/p216-$V-run.txt"
