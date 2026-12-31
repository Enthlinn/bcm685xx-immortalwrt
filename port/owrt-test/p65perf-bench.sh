#!/system/bin/sh
url="$1"; secs="$2"; n="$3"
rm -f /data/local/tmp/bench_*.out
i=1
while [ "$i" -le "$n" ]; do
  /system/bin/curl -s --max-time "$secs" -o /dev/null -w "%{speed_download} %{size_download} %{time_total}\n" "$url" > "/data/local/tmp/bench_$i.out" &
  i=$((i+1))
done
wait
cat /data/local/tmp/bench_*.out