#!/bin/sh
for c in "driver rnr_regs get cfg_pc_sts 1" "driver rnr_regs sts 1" "driver rnr_regs get trace_config 1" "driver rnr_regs get rnr_freq 1" "driver rnr_regs rnr_quad get general_config_profiling_config 0" "driver drv_shell dt 1 0" "driver ubus_slv get profiling_status"; do
  echo "===CMD: $c"
  dmesg -c >/dev/null
  /tmp/bdmfcli "$c"
  echo "RC=$?"
  sleep 1
  dmesg -c
  echo "===END"
done > /tmp/p135_probe.out 2>&1
echo PROBEDONE
