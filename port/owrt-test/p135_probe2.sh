#!/bin/sh
for c in "driver rnr_regs get cfg_pc_sts RNR_1" "driver rnr_regs sts RNR_1" "driver rnr_regs get trace_config RNR_1" "driver rnr_regs grc RNR_1" "driver rnr_regs rnr_quad get general_config_profiling_config RNR_QUAD_0" "driver drv_shell dt RNR_1 0" "driver rnr_regs get rnr_freq RNR_1"; do
  echo "===CMD: $c"
  dmesg -c >/dev/null
  /tmp/bdmfcli "$c"
  echo "RC=$?"
  sleep 1
  dmesg -c
  echo "===END"
done > /tmp/p135_probe2.out 2>&1
echo PROBE2DONE
