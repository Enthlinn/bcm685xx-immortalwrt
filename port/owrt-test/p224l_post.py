#!/usr/bin/env python3
import sys, json, time
sys.path.insert(0, '/home/enthlinn/BGW320/port/owrt-test')
import p224_round as pr
import p224_supp as sup
sup.set_prefix('p224l-aging')
out = {}
t, p0 = sup.board_arl('post-arl-before-restore')
out['arl_before_restore'] = pr.compact_arl(p0)
print('ARL_BEFORE_RESTORE entries=%s age=%s' % (sorted(p0.get('entries', {}).keys()), {k:p0.get(k) for k in ('age_ticks','age_kept','age_removed')}), flush=True)
psout, rc = sup.ps_run('spoof-restore', ['-Action','restore','-IfIndex','27','-Key','0019','-SpoofHex',sup.SPOOF_MAC_HEX,'-OriginalHex',sup.ORIG_MAC_HEX])
out['restore_rc'] = rc; out['restore_out'] = psout
ok = pr.wait_host_up(27, 20)
print('HOST27_UP', ok, flush=True)
r = pr.run_udp('relearn-orig-27', 27, '192.168.1.101', 20, pr.BOARD_MAC, pr.BOARD_IP, packets=2, interval_ms=150, payload=64, timeout=60)
out['send'] = {'rc': r['rc'], 'send': r['send'], 'stats': r['stats']}
time.sleep(2.0)
t1, p1 = sup.board_arl('post-arl-after-restore')
out['arl_after_restore'] = pr.compact_arl(p1)
print('ARL_AFTER_RESTORE has_orig=%s has_spoof=%s entries=%s age=%s' % ('00:16:31:f0:79:8d' in p1.get('entries', {}), sup.SPOOF_MAC_COL in p1.get('entries', {}), sorted(p1.get('entries', {}).keys()), {k:p1.get(k) for k in ('age_ticks','age_kept','age_removed')}), flush=True)
out['dmesg'] = pr.sh("dmesg | grep -Ei 'arl_learn|moved|learned|aged|removed|arl_age|bridge_fdb' | tail -40", 20, 'post-relearn-dmesg')
print('DMESG', sup.clean(out['dmesg'])[-1200:], flush=True)
pair = pr.pair_bench('aging-lanpair', 14, 20, duration=8, sample_s=5, bidir=False)
out['lanpair'] = pair
s = pair.get('sample') or {}
print('LANPAIR sample_cpu=%s dev=%s irq=%s hostdelta=%s' % (s.get('cpu_delta'), pair.get('board_dev_delta_total'), pair.get('board_irq_delta_total'), pair.get('host_stats_delta')), flush=True)
pr.save('post-summary', json.dumps(out, indent=2, default=str))
fin = sup.aging_finish()
print('POST_DONE', flush=True)
