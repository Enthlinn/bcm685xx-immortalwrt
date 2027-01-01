#!/bin/bash
# Run one p218 variant round: HA off -> cold boot p218f/p218 -> variant test -> HA off.
# Usage: bash port/owrt-test/p218_round.sh <f|c>
set -u
V=$1
case "$V" in f) TAG=p218f;; c) TAG=p218;; *) echo "usage: $0 <f|c>"; exit 2;; esac
cd /home/enthlinn/BGW320
LOG=port/owrt-test/logs
HAP=/home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py
mkdir -p "$LOG"
echo "[$(date +%T)] round $TAG start"
python3 "$HAP" off > "$LOG/$TAG-haoff-pre.txt" 2>&1
python3 "$HAP" status >> "$LOG/$TAG-haoff-pre.txt" 2>&1
echo "[$(date +%T)] booting TAG=$TAG"
IFINDEX=20 SET_PORT=1 TAG="$TAG" timeout 310 python3 port/owrt-test/p125_boot.py > "$LOG/$TAG-boot.out" 2>&1
BRC=$?
echo "[$(date +%T)] boot rc=$BRC"
grep -E 'booted|panic|CFE|ldt|Loading' "$LOG/$TAG-boot.out" | tail -8
python3 port/owrt-test/p218_variant.py "$V" > "$LOG/$TAG-run.txt" 2>&1
RC=$?
echo "[$(date +%T)] variant test rc=$RC; copying serial and HA off"
cp /mnt/c/temp/serial.log "$LOG/$TAG-serial-tail.log" 2>/dev/null
cp "$LOG/board-$TAG.log" "$LOG/$TAG-board.log" 2>/dev/null
python3 "$HAP" off > "$LOG/$TAG-haoff.txt" 2>&1
python3 "$HAP" status >> "$LOG/$TAG-haoff.txt" 2>&1
echo "[$(date +%T)] round $TAG done rc=$RC"
tail -30 "$LOG/$TAG-run.txt"
