#!/usr/bin/env python3
"""p222c0b fallback (arl_learn=0) board test round."""
import importlib.util, json, os, sys, time, subprocess
BASE='/home/enthlinn/BGW320/port/owrt-test/p222_round.py'
spec=importlib.util.spec_from_file_location('p222', BASE); m=importlib.util.module_from_spec(spec); sys.argv=['p222','x']; spec.loader.exec_module(m); sys.argv=['p222c0b']
OUT={}
def rec(k,v):
    OUT[k]=v; m.save('p222-c0b-summary', json.dumps(OUT, ensure_ascii=False, indent=2)); print('DONE', k, flush=True)

try:
    host_pre=m.host_baseline('c0b-host-pre')
    rec('host_pre', host_pre[-1500:])
    # stage state
    b={}
    b['uname']=m.sh('uname -r; cat /proc/cmdline; uptime',15,'c0b-boot-id')
    b['loaded']=m.sh("dmesg | grep -E 'm3-.*p222|p222 loaded' | head -3",15,'c0b-boot-loaded')
    b['arl0']=m.arl_snapshot('c0b-base')
    b['br']=m.sh('brctl show br-lan; echo ===FDB; brctl showmacs br-lan | head -20',15,'c0b-boot-br')
    b['links']=m.sh("for i in m3lan0 m3lan1 m3lan4 m3sfp0 br-lan; do echo -n \"$i \"; cat /sys/class/net/$i/operstate; cat /sys/class/net/$i/carrier 2>&1; done",20,'c0b-boot-links')
    b['irq0']=m.sh("grep -E '^ *(36|39|40|52|53|54):' /proc/interrupts",15,'c0b-boot-irq')
    rec('boot', b)

    # manager before perf
    mg={}
    mg['pre']=m.board_ping_hosts('c0b-mgmt-pre')
    rec('mgmt_pre', mg['pre'])

    specs=[('c0b-14-20',14,20,15,5,False),('c0b-12-20',12,20,12,5,False),('c0b-14-12',14,12,12,5,False),
           ('c0b-14-20-bidir',14,20,10,5,True),('c0b-20-27',20,27,10,5,False),('c0b-27-20',27,20,10,5,False)]
    pairs={}
    for name,s,d,dur,ss,bi in specs:
        r=m.pair_bench(name,s,d,duration=dur,sample_s=ss,bidir=bi)
        pairs[name]={'send':{k:v.get('send') for k,v in r.get('udp',{}).items()},
                     'stats':{k:v.get('stats') for k,v in r.get('udp',{}).items()},
                     'sample':r.get('sample'),'host_stats_delta':r.get('host_stats_delta'),
                     'board_dev_delta_total':r.get('board_dev_delta_total'),
                     'board_irq_delta_total':r.get('board_irq_delta_total'),
                     'board_cpu_delta_sample':r.get('board_cpu_delta_sample')}
        rec('pair_'+name, pairs[name])
    rec('pairs', pairs)

    # management under load: if14 -> if20 15s, test host ping .77, ssh, board ping .100/.101
    load={}
    p=m.start_udp_bg('c0b-load-14-20',14,'192.168.1.171',20,'00-E0-1A-5C-24-A6','192.168.1.229',15)
    time.sleep(2)
    t=time.time()
    load['hostping']=m.ps_cmd('ping.exe -n 3 -w 1500 -S 192.168.1.100 192.168.1.77',20)
    load['ssh']=m.ps_cmd("$c=New-Object System.Net.Sockets.TcpClient; try { $c.Client.Bind((New-Object System.Net.IPEndPoint([System.Net.IPAddress]::Parse('192.168.1.100'),0))); $c.Connect('192.168.1.77',22); 'SSH_TCP_OPEN' } catch { 'SSH_TCP_FAIL '+$_.Exception.Message } finally { $c.Close() }",15)
    load['board_ping_100']=m.sh('ping -c 3 -W 2 192.168.1.100',15,'c0b-load-boardping-100')
    load['board_ping_101']=m.sh('ping -c 3 -W 2 192.168.1.101',15,'c0b-load-boardping-101')
    out=load.get('hostping','')
    try:
        o,_=p.communicate(timeout=30)
    except Exception:
        p.kill(); o,_=p.communicate()
    m.save('p222-c0b-load-ps', o)
    ev=m.parse_ps_events(o)
    load['load_send']=ev.get('HWPERF_SEND',[{}])[-1]
    load['load_stats']=ev.get('HWPERF_STATS',[{}])[-1]
    rec('mgmt_load', load)

    # mc/bc tests (custom tags)
    mc={}
    for name,kw in (('broadcast',{'broadcast':True}),('multicast',{'multicast':True})):
        b0=m.board_quick('c0b-m'+name+'-pre')
        u=m.run_udp('c0b-mc-'+name,14,'192.168.1.171',20,'FF-FF-FF-FF-FF-FF' if name=='broadcast' else '01-00-5E-01-01-01','192.168.1.255' if name=='broadcast' else '239.1.1.1',packets=10,interval_ms=50,pktmon=True,**kw)
        time.sleep(1)
        b1=m.board_quick('c0b-m'+name+'-post')
        mc[name]={'udp':{'send':u.get('send'),'stats':u.get('stats')},
                  'dev_delta':m.parse_delta(b0['dev'],b1['dev'],list(b0['dev'].keys())),
                  'irq_delta':{k:b1['irq'].get(k,0)-b0['irq'].get(k,0) for k in ('36','39','40','52','53','54')}}
    rec('mcbc', mc)

    # unknown DA / known DA
    unk={}
    b0=m.board_quick('c0b-unk-pre'); a0=m.arl_snapshot('c0b-unk-pre')
    u1=m.run_udp('c0b-unk-1',14,'192.168.1.171',20,'02-00-00-00-00-99','192.168.1.229',packets=2,interval_ms=100,timeout=40)
    time.sleep(0.5)
    b1=m.board_quick('c0b-unk-post'); a1=m.arl_snapshot('c0b-unk-post')
    dm=m.dmesg_filter('arl|bridge|fdb|unknown|flood','c0b-unk-post')
    m.sh('ping -c 2 -W 2 192.168.1.100',12,'c0b-known-boardping')
    b2=m.board_quick('c0b-known-pre')
    u2=m.run_udp('c0b-known-1',14,'192.168.1.171',20,'00-E0-1A-5C-24-A6','192.168.1.230',packets=5,interval_ms=100,pktmon=True,timeout=40)
    time.sleep(0.5)
    b3=m.board_quick('c0b-known-post')
    unk={'unknown':{'send':u1.get('send'),'stats':u1.get('stats'),'dev_delta':m.parse_delta(b0['dev'],b1['dev'],list(b0['dev'].keys())),'irq_delta':{k:b1['irq'].get(k,0)-b0['irq'].get(k,0) for k in ('36','39','40','52','53','54')},'arl_before':a0,'arl_after':a1,'dmesg':dm},
         'known':{'send':u2.get('send'),'stats':u2.get('stats'),'dev_delta':m.parse_delta(b2['dev'],b3['dev'],list(b2['dev'].keys())),'irq_delta':{k:b3['irq'].get(k,0)-b2['irq'].get(k,0) for k in ('36','39','40','52','53','54')}}}
    rec('unknown', unk)

    # final state
    fin={}
    fin['arl']=m.arl_snapshot('c0b-final')
    fin['m2fc']=m.sh("grep -E 'm2_reason full|total=' /sys/kernel/debug/xrdp_m3/m2_fc | tail -3",15,'c0b-final-m2fc')
    fin['fdb']=m.sh('bridge fdb show br br-lan 2>&1 | head -40; echo ===BRCTL; brctl showmacs br-lan 2>&1 | head -30',15,'c0b-final-fdb')
    fin['dmesg']=m.sh("dmesg | grep -Ei 'arl_learn|bridge_fdb|unknown|flood|p222 loaded' | tail -30",15,'c0b-final-dmesg')
    fin['oops']=m.sh("dmesg | grep -Ei 'Oops|BUG:|Call Trace|Kernel panic' | tail -10",15,'c0b-final-oops')
    fin['mmc']=m.sh('grep -i mmcblk /proc/cmdline; grep -i mmc /proc/mounts | head -2',15,'c0b-final-mmc')
    rec('final', fin)
except Exception as e:
    import traceback; traceback.print_exc(); rec('error', str(e))
