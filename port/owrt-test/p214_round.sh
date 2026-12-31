#!/bin/bash
# Run one p214 variant round: HA off -> cold boot p214<V> -> variant test -> HA off.
# Usage: bash port/owrt-test/p214_round.sh <A|C|D|F|B|F2>
set -u
V=$1
cd /home/enthlinn/BGW320
LOG=port/owrt-test/logs
HAP=/home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py
mkdir -p "$LOG"
echo "[$(date +%T)] round $V start"
python3 "$HAP" off > "$LOG/p214-$V-haoff-pre.txt" 2>&1
python3 "$HAP" status >> "$LOG/p214-$V-haoff-pre.txt" 2>&1
echo "[$(date +%T)] ha off done; booting TAG=p214$V"
IFINDEX=20 SET_PORT=1 TAG="p214$V" timeout 310 python3 port/owrt-test/p125_boot.py > "$LOG/p214-$V-boot.out" 2>&1
echo "[$(date +%T)] boot rc=$?; starting variant test"
python3 port/owrt-test/p214_variant.py "$V" > "$LOG/p214-$V-run.txt" 2>&1
RC=$?
echo "[$(date +%T)] variant test rc=$RC; copying serial and HA off"
cp /mnt/c/temp/serial.log "/tmp/serial_p214$V.log" 2>/dev/null
cp /mnt/c/temp/serial.log "$LOG/board-p214$V-serial-tail.log" 2>/dev/null
python3 "$HAP" off > "$LOG/p214-$V-haoff.txt" 2>&1
python3 "$HAP" status >> "$LOG/p214-$V-haoff.txt" 2>&1
echo "[$(date +%T)] round $V done rc=$RC"
tail -20 "$LOG/p214-$V-run.txt"
