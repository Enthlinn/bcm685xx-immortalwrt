#!/usr/bin/env python3
# p219 force_ic=1 TCAM cmd-table / rule test (board already booted with TAG=p219)
# Reuses serial/PS1/e5 parsers from p218_variant.py.
import os, re, sys, time, json, importlib.util, threading

_HERE = os.path.dirname(os.path.abspath(__file__))
_old_argv = sys.argv[:]
sys.argv = [sys.argv[0], 'f']
spec = importlib.util.spec_from_file_location('p218v', os.path.join(_HERE, 'p218_variant.py'))
m = importlib.util.module_from_spec(spec)
spec.loader.exec_module(m)
sys.argv = _old_argv
m.PREFIX = 'p219'
m.CALLNO = 0

LOGDIR = m.LOGDIR
sh = m.sh
clean_lines = m.clean_lines
read_reason_and_dev = m.read_reason_and_dev
parse_bbh = m.parse_bbh
parse_tcam_flow = m.parse_tcam_flow
parse_tcam_cnt = m.parse_tcam_cnt
parse_e5scan = m.parse_e5scan
parse_e5detail = m.parse_e5detail
pktmon_summary = m.pktmon_summary
parse_ps_stats = m.parse_ps_stats
dev_delta = m.dev_delta
run_ps1 = m.run_ps1
ps = m.ps
logpath = m.logpath

DMEM = '/sys/kernel/debug/xrdp_m3/rnr_dmem'
TCAM_FLOW = '/sys/kernel/debug/xrdp_m3/tcam_flow'
TCAM_CNT = '/sys/kernel/debug/xrdp_m3/tcam_cnt'
E5_PB = '/sys/kernel/debug/xrdp_m3/e5_dump_pb'
M2_FC = '/sys/kernel/debug/xrdp_m3/m2_fc'

res = []
def note(s):
    print(s, flush=True); res.append(s)

def dmem(name):
    p = logpath(name)
    txt = sh(f"cat {DMEM}", 60, name)
    return txt, p

def dump_e5(tag):
    pb = sh(f"cat {E5_PB}", 35, f'{tag}-e5scan')
    cand = parse_e5scan(pb)
    out = {'scan': cand[:12], 'details': []}
    for c in cand[:10]:
        dn = f"{tag}-e5detail-c{c['core']}b{c['buf']}"
        sh(f"echo '{c['core']} {c['buf']}' > {E5_PB}", 25, f'{tag}-e5sel-c{c["core"]}b{c["buf"]}')
        dt = sh(f"cat {E5_PB}", 35, dn)
        pd = parse_e5detail(dt)
        if pd: out['details'].append(pd)
    return out

def tcam_snaps(prefix):
    tcf = sh(f"cat {TCAM_FLOW}", 30, f'{prefix}-tcam')
    tcnt = sh(f"cat {TCAM_CNT}", 25, f'{prefix}-tcam-cnt')
    return parse_tcam_flow(tcf), parse_tcam_cnt(tcnt)

def add_rule(name, rule):
    sh(f"echo 'add {rule}' > {TCAM_FLOW}", 25, f'{name}-add-cmd')
    sh("dmesg | grep -E 'p219 tcam_flow|p218 tcam_flow|p217 tcam_flow' | tail -10", 25, f'{name}-add-dmesg')
    return tcam_snaps(f'{name}-add')

def del_rule(name):
    sh(f"echo 'del' > {TCAM_FLOW}", 25, f'{name}-del-cmd')
    sh("dmesg | grep -E 'p219 tcam_flow|p218 tcam_flow|p217 tcam_flow' | tail -6", 25, f'{name}-del-dmesg')
    return tcam_snaps(f'{name}-del')

def do_send_test(name):
    out = {'name': name}
    def worker():
        try: box['out'] = run_ps1(name, 1, 20000, 230)
        except Exception as e: box['out'] = f'PS1_ERROR: {e}'
    box = {}
    th = threading.Thread(target=worker, daemon=True); th.start()
    time.sleep(3.4)
    th.join(timeout=245)
    host = box.get('out', 'PS1_TIMEOUT')
    open(logpath(f'{name}-host.txt'), 'w').write(host)
    out['host_stats'] = parse_ps_stats(host)
    note(f'{name}_HOST: ' + out['host_stats'][:800])
    summ = pktmon_summary(name)
    out['pktmon'] = summ
    open(logpath(f'{name}-capture-summary.txt'), 'w').write(
        f"tag={name}\nlines={summ.get('lines')} blocks={summ.get('blocks')}\n"
        f"test UDP 12352->54332: Tx={summ['tx']} Rx={summ['rx']}\n"
        f"rewritten L2 DA 00-E0-1A-5C-24-A6 SA 20-78-52-C9-7D-3C: total={summ['rewrite']} test_udp={summ['test_rewrite']}\n"
        + '\n'.join(summ.get('sample_rewrites', [])) + '\n' + '\n'.join(summ.get('sample_test_rewrites', [])) + '\n')
    note(f'{name}_PKTMON: lines={summ.get("lines")} blocks={summ.get("blocks")} Tx={summ["tx"]} Rx={summ["rx"]} rewrites={summ["rewrite"]} test_rewrite={summ["test_rewrite"]} err={summ.get("error","")}')
    return out

def main():
    # 1. boot / overlay / env
    boot = sh("uname -r; cat /proc/cmdline; echo ===OV; grep xrdp_m3_probe /etc/modules.d/60-xrdp-m3; echo ===DM; dmesg | grep -E 'p219|p218|tcam|force_ic|loaded' | tail -80", 60, 'bootcheck')
    for l in clean_lines(boot, '6.18'): note('BOOT: ' + l[:500])
    if '6.18' in boot: note('BOOT_KERNEL: 6.18.69 present')
    for l in clean_lines(boot, 'xrdp_m3_probe'): note('OVERLAY: ' + l[:900])
    for l in clean_lines(boot, 'p219'): note('BOOT_DM: ' + l[:900])
    for l in clean_lines(boot, 'm3-'): note('BOOT_DM: ' + l[:900])
    mk = sh("dmesg | grep -E 'm3-2027|p219 loaded|p218 loaded|p217 loaded' | tail -12", 25, 'boot-marker')
    for l in clean_lines(mk, 'loaded'): note('MARKER: ' + l[:900])

    # 2. base
    tcf0, cnt0 = tcam_snaps('base')
    note('BASE_TCAM_ENV: ' + (tcf0.get('env') or '')[:500])
    note('BASE_TCAM_NOACTIVE: ' + str(tcf0.get('no_active')))
    note('BASE_TCAM_CNT: ' + ' | '.join(cnt0.get('raw','').splitlines())[:900])
    r0, d0, fc0 = read_reason_and_dev('base', 'base')
    for l in clean_lines(fc0, 'm2_fc cfg'): note('BASE_CFG: ' + l[:1000])
    note('BASE_REASON: ' + ' '.join(f'{k}={r0.get(k,0)}' for k in ('total','r2','r12','r16','r41','r42','r56')))
    note('BASE_DEV: ' + ' ; '.join(f"{k} rxP={v['rxP']} txP={v.get('txP',0)}" for k, v in d0.items()))
    note('BASE_BBH: ' + ' | '.join(parse_bbh(sh(f"cat /sys/kernel/debug/xrdp_m3/bbh_cnt", 25, 'bbh-base'))))
    sh(f"cat /sys/kernel/debug/xrdp_m3/m2_natc | grep -E 'state:|decoded|read:'", 20, 'natc-base')
    e5b = dump_e5('base')
    note('BASE_E5SCAN: ' + ' ; '.join(f"c{x['core']}b{x['buf']}(res2={x['res2']},f24={x['f24']},W0q={x['W0q']})" for x in e5b['scan'])[:900])
    dmem('p219-dmem-base.txt')
    note('DMEM_BASE_SAVED: p219-dmem-base.txt')

    # 3. Test A: table5 in=1 forward
    name = 'A_us5_in1_fwd'
    rule = 'table=5 match=0 in=1 action=forward'
    note(f'=== TEST {name}: {rule}')
    tcf, cnt = add_rule(name, rule)
    note(f'{name}_ADD_ENV: ' + (tcf.get('env') or '')[:400])
    for l in tcf.get('last', []): note(f'{name}_ADD_LAST: ' + l[:900])
    note(f'{name}_ADD_CNT: ' + ' | '.join(cnt.get('raw','').splitlines())[:800])
    dmem(f'p219-dmem-{name}-a1.txt')
    r_pre, d_pre, _ = read_reason_and_dev(name, 'pre')
    outA = do_send_test(name)
    tcf_p, cnt_p = tcam_snaps(f'{name}-post')
    note(f'{name}_POST_ENV: ' + (tcf_p.get('env') or '')[:300])
    for l in tcf_p.get('last', []): note(f'{name}_POST_LAST: ' + l[:900])
    note(f'{name}_POST_CNT: ' + ' | '.join(cnt_p.get('raw','').splitlines())[:900])
    dmem(f'p219-dmem-{name}-a2.txt')
    e5 = dump_e5(name)
    outA['e5'] = e5
    outA['tcam_add'] = tcf; outA['tcam_post'] = tcf_p; outA['cnt_add'] = cnt; outA['cnt_post'] = cnt_p
    r_post, d_post, _ = read_reason_and_dev(name, 'post')
    note(f'{name}_REASON: ' + ' '.join(f'{k}={r_post.get(k,0)}' for k in ('total','r2','r12','r16','r41','r42','r56')))
    note(f'{name}_DELTA: total+{r_post.get("total",0)-r_pre.get("total",0)} r2+{r_post.get("r2",0)-r_pre.get("r2",0)} r16+{r_post.get("r16",0)-r_pre.get("r16",0)} r41+{r_post.get("r41",0)-r_pre.get("r41",0)} r56+{r_post.get("r56",0)-r_pre.get("r56",0)}')
    note(f'{name}_DEV: ' + dev_delta(d_pre, d_post))
    note(f'{name}_BBH: ' + ' | '.join(parse_bbh(sh(f"cat /sys/kernel/debug/xrdp_m3/bbh_cnt", 25, f'{name}-bbh-post'))))
    sh(f"cat /sys/kernel/debug/xrdp_m3/m2_natc | grep -E 'state:|decoded|read:'", 20, f'{name}-natc-post')
    for d in e5['details']:
        note(f"{name}_E5 c{d.get('core')}b{d.get('buf')}: scr_hit={d.get('scr_hit')} nz={d.get('scr_key_nonzero')} key={d.get('scratch_key','')[:96]} res={d.get('scratch_res','')} res0..7={(d.get('detail') or {}).get('res0..7','')[:128]}")
    tcf_d, cnt_d = del_rule(name)
    dmem(f'p219-dmem-{name}-a3.txt')
    note(f'{name}_DEL_CNT: ' + ' | '.join(cnt_d.get('raw','').splitlines())[:900])
    outA['cnt_del'] = cnt_d; outA['tcam_del'] = tcf_d
    all_tests = [outA]

    # 4. Test B: table4 in=2 forward (p218f ds4_in2 same key)
    name = 'B_ds4_in2_fwd'
    rule = 'table=4 match=0 in=2 action=forward'
    note(f'=== TEST {name}: {rule}')
    tcf, cnt = add_rule(name, rule)
    for l in tcf.get('last', []): note(f'{name}_ADD_LAST: ' + l[:900])
    dmem(f'p219-dmem-{name}-a1.txt')
    r_pre, d_pre, _ = read_reason_and_dev(name, 'pre')
    outB = do_send_test(name)
    tcf_p, cnt_p = tcam_snaps(f'{name}-post')
    for l in tcf_p.get('last', []): note(f'{name}_POST_LAST: ' + l[:900])
    note(f'{name}_POST_CNT: ' + ' | '.join(cnt_p.get('raw','').splitlines())[:900])
    dmem(f'p219-dmem-{name}-a2.txt')
    e5 = dump_e5(name)
    outB['e5'] = e5
    outB['tcam_add'] = tcf; outB['tcam_post'] = tcf_p; outB['cnt_add'] = cnt; outB['cnt_post'] = cnt_p
    r_post, d_post, _ = read_reason_and_dev(name, 'post')
    note(f'{name}_REASON: ' + ' '.join(f'{k}={r_post.get(k,0)}' for k in ('total','r2','r12','r16','r41','r42','r56')))
    note(f'{name}_DELTA: total+{r_post.get("total",0)-r_pre.get("total",0)} r2+{r_post.get("r2",0)-r_pre.get("r2",0)} r16+{r_post.get("r16",0)-r_pre.get("r16",0)} r41+{r_post.get("r41",0)-r_pre.get("r41",0)} r56+{r_post.get("r56",0)-r_pre.get("r56",0)}')
    note(f'{name}_DEV: ' + dev_delta(d_pre, d_post))
    for d in e5['details']:
        note(f"{name}_E5 c{d.get('core')}b{d.get('buf')}: scr_hit={d.get('scr_hit')} nz={d.get('scr_key_nonzero')} key={d.get('scratch_key','')[:96]} res={d.get('scratch_res','')} res0..7={(d.get('detail') or {}).get('res0..7','')[:128]}")
    tcf_d, cnt_d = del_rule(name)
    dmem(f'p219-dmem-{name}-a3.txt')
    outB['cnt_del'] = cnt_d; outB['tcam_del'] = tcf_d
    all_tests.append(outB)

    # 5. Test C: table5 in=2, table4 in=1 (add -> dmem -> del)
    for name, rule in [('C1_us5_in2_fwd', 'table=5 match=0 in=2 action=forward'),
                       ('C2_ds4_in1_fwd', 'table=4 match=0 in=1 action=forward')]:
        note(f'=== TEST {name}: {rule}')
        tcf, cnt = add_rule(name, rule)
        for l in tcf.get('last', []): note(f'{name}_ADD_LAST: ' + l[:900])
        dmem(f'p219-dmem-{name}-after-add.txt')
        tcf_d, cnt_d = del_rule(name)
        dmem(f'p219-dmem-{name}-after-del.txt')
        all_tests.append({'name': name, 'tcam_add': tcf, 'cnt_add': cnt, 'tcam_del': tcf_d, 'cnt_del': cnt_d})

    # 6. cleanup + postcheck
    hclean = ps("Remove-NetRoute -DestinationPrefix '10.0.0.2/32' -InterfaceIndex 14 -Confirm:$false -ErrorAction SilentlyContinue; Remove-NetNeighbor -InterfaceIndex 14 -IPAddress '192.168.1.77' -Confirm:$false -ErrorAction SilentlyContinue; Get-NetAdapter -InterfaceIndex 12,14,20,27 | Format-Table ifIndex,Status,LinkSpeed,MacAddress -AutoSize", 60)
    open(logpath('host-cleanup.txt'), 'w').write(hclean)
    postck = sh("uname -r; cat /proc/cmdline; lsmod | grep xrdp; cat /proc/interrupts | grep -E 'xrdp_m3| 36:'; n=$(dmesg | grep -ciE 'Oops|BUG:|WARNING:|Call Trace|panic'); echo OOPSLIKE=$n; uptime", 35, 'postcheck')
    note('POSTCHECK: ' + ' | '.join(postck.strip().splitlines()[-7:])[:900])
    sh("dmesg | grep -E 'Oops|BUG:|WARNING:|Call Trace|panic' | tail -15", 25, 'dmesg-warn')
    open(logpath('summary.txt'), 'w').write('\n'.join(res) + '\n')
    open(logpath('results.json'), 'w').write(json.dumps({'tests': all_tests}, indent=1, ensure_ascii=False))

if __name__ == '__main__':
    main()
