#!/bin/bash
# Run one p217 variant round: HA off -> cold boot p217<V> -> variant test -> HA off.
# Usage: bash port/owrt-test/p217_round.sh <f|u|d|p>
set -u
V=$1
cd /home/enthlinn/BGW320
LOG=port/owrt-test/logs
HAP=/home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py
mkdir -p "$LOG"
echo "[$(date +%T)] round $V start"
python3 "$HAP" off > "$LOG/p217-$V-haoff-pre.txt" 2>&1
python3 "$HAP" status >> "$LOG/p217-$V-haoff-pre.txt" 2>&1
echo "[$(date +%T)] ha off done; booting TAG=p217$V"
IFINDEX=20 SET_PORT=1 TAG="p217$V" timeout 310 python3 port/owrt-test/p125_boot.py > "$LOG/p217-$V-boot.out" 2>&1
BRC=$?
echo "[$(date +%T)] boot rc=$BRC; starting variant test"
grep -E 'booted|panic|CFE|ldt|Loading' "$LOG/p217-$V-boot.out" | tail -8
python3 port/owrt-test/p217_variant.py "$V" > "$LOG/p217-$V-run.txt" 2>&1
RC=$?
echo "[$(date +%T)] variant test rc=$RC; copying serial and HA off"
cp /mnt/c/temp/serial.log "/tmp/serial_p217$V.log" 2>/dev/null
cp /mnt/c/temp/serial.log "$LOG/p217-$V-serial-tail.log" 2>/dev/null
cp "$LOG/board-p217$V.log" "$LOG/p217-$V-board.log" 2>/dev/null
python3 "$HAP" off > "$LOG/p217-$V-haoff.txt" 2>&1
python3 "$HAP" status >> "$LOG/p217-$V-haoff.txt" 2>&1
echo "[$(date +%T)] round $V done rc=$RC"
tail -25 "$LOG/p217-$V-run.txt"
