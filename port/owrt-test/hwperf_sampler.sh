#!/bin/sh
TAG=$1; SECS=${2:-30}; OUT=/tmp/hwperf-samples-$TAG.txt
: > $OUT
i=0
while [ $i -le $SECS ]; do
  ts=$(cut -d' ' -f1 /proc/uptime)
  cpu=$(head -1 /proc/stat)
  irq=$(awk '/xrdp_m3_rx/{print $2}' /proc/interrupts)
  dev=$(awk '/m3lan0:|m3lan1:|m3lan4:|m3sfp0:|br-lan:/{gsub(":","",$1); printf "%s:rxp=%s,rxb=%s,txp=%s,txb=%s;",$1,$3,$2,$11,$10}' /proc/net/dev)
  fc=$(cat /sys/kernel/debug/xrdp_m3/m2_fc 2>/dev/null | grep 'm2_reason total' | sed 's/^.*m2_reason //')
  txp=$(cat /sys/kernel/debug/xrdp_m3/m9_tx_fpm 2>/dev/null | awk '/txp\[/{printf "%s:sent=%s,alloc_fail=%s;", $3, $6, $8} /sw fpm/{printf "sw_alloc=%s,sw_fail=%s;",$4,$5}')
  bbh=$(cat /sys/kernel/debug/xrdp_m3/bbh_cnt 2>/dev/null | tr '\n' ',' )
  temp=NA
  for t in /sys/class/thermal/thermal_zone*/temp /sys/class/hwmon/hwmon*/temp*_input; do [ -r "$t" ] && temp=$(cat "$t") && break; done
  load=$(cut -d' ' -f1-3 /proc/loadavg)
  cores=$(awk '/^cpu[0-9]/{printf "%s=%s/%s/%s/%s;",$1,$2,$4,$5,$8}' /proc/stat)
  echo "S $i ts=$ts cpu=$cpu irq36=$irq dev=$dev fc=$fc txp=$txp bbh=$bbh temp=$temp load=$load cores=$cores" >> $OUT
  i=$((i+1))
  sleep 1
done
echo "DONE $TAG" >> $OUT
