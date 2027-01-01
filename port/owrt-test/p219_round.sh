#!/bin/bash
# p219: HA off -> cold boot TAG=p219 -> test -> copy logs -> HA off
set -u
cd /home/enthlinn/BGW320
LOG=port/owrt-test/logs
HAP=/home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py
mkdir -p "$LOG"
echo "[$(date +%T)] p219 round start"
python3 "$HAP" off > "$LOG/p219-haoff-pre.txt" 2>&1
python3 "$HAP" status >> "$LOG/p219-haoff-pre.txt" 2>&1
echo "[$(date +%T)] booting TAG=p219"
IFINDEX=20 SET_PORT=1 TAG=p219 timeout 310 python3 port/owrt-test/p125_boot.py > "$LOG/p219-boot.out" 2>&1
BRC=$?
echo "[$(date +%T)] boot rc=$BRC"
grep -E 'booted|panic|CFE|ldt|Loading' "$LOG/p219-boot.out" | tail -8
python3 port/owrt-test/p219_variant.py > "$LOG/p219-run.txt" 2>&1
RC=$?
echo "[$(date +%T)] variant test rc=$RC; copying serial and HA off"
cp /mnt/c/temp/serial.log "$LOG/p219-serial-tail.log" 2>/dev/null
cp "$LOG/board-p219.log" "$LOG/p219-board.log" 2>/dev/null
python3 "$HAP" off > "$LOG/p219-haoff.txt" 2>&1
python3 "$HAP" status >> "$LOG/p219-haoff.txt" 2>&1
echo "[$(date +%T)] p219 round done rc=$RC"
tail -40 "$LOG/p219-run.txt"
