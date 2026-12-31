#!/usr/bin/env python3
import re, os, sys, glob, json
def parse(raw, sender=None):
    txt=open(raw,errors='replace').read().replace('\r','')
    lines=[l for l in txt.splitlines() if l.startswith('S ')]
    def one(l):
        d={}
        m=re.match(r'S (\d+) ts=([\d.]+)',l); d['i']=int(m.group(1)); d['ts']=float(m.group(2))
        m=re.search(r'cpu=cpu\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)',l)
        d['cpu']=tuple(int(x) for x in m.groups())
        d['irq36']=int(re.search(r'irq36=(\d+)',l).group(1))
        d['dev']={}
        for m in re.finditer(r'(m3lan0|m3lan1|m3lan4|m3sfp0|br-lan):rxp=(\d+),rxb=(\d+),txp=(\d+),txb=(\d+)',l):
            d['dev'][m.group(1)]=tuple(int(x) for x in m.groups()[1:])
        m=re.search(r'fc=total=(\d+) flow\(r2\)=(\d+) unknown_sa\(r16\)=(\d+) ip_flow_miss\(r41\)=(\d+)',l)
        d['fc']=tuple(int(x) for x in m.groups())
        d['txp']={int(m.group(1)):int(m.group(2)) for m in re.finditer(r'txp\[(\d+)\]:sent=sent=(\d+),alloc_fail=alloc_fail=(\d+)',l)}
        m=re.search(r'sw_alloc=fpm_alloc_ok=(\d+),sw_fail=fpm_alloc_fail=(\d+)',l); d['sw']=tuple(int(x) for x in m.groups())
        return d
    if not lines: return {'error':'no samples','raw':raw}
    S=[one(l) for l in lines]
    a,b=S[0],S[-1]
    dt=b['ts']-a['ts']
    dcpu=[b['cpu'][i]-a['cpu'][i] for i in range(7)]
    tot=sum(dcpu)
    d={'tag':os.path.basename(raw).replace('hwperf-','').replace('-raw.txt',''),'n':len(S),'dt':round(dt,2),
       'irq36_delta':b['irq36']-a['irq36'],
       'cpu_ticks':dcpu,'cpu_user_pct':round(100*(dcpu[0]+dcpu[1])/tot,2) if tot else 0,
       'cpu_sys_pct':round(100*(dcpu[2]+dcpu[5])/tot,2) if tot else 0,
       'cpu_softirq_pct':round(100*dcpu[6]/tot,2) if tot else 0,
       'cpu_idle_pct':round(100*(dcpu[3]+dcpu[4])/tot,2) if tot else 0,
       'fc_delta':tuple(b['fc'][i]-a['fc'][i] for i in range(4)),
       'dev_delta':{k:tuple(b['dev'][k][i]-a['dev'][k][i] for i in range(4)) for k in a['dev']},
       'txp_delta':{k:b['txp'][k]-a['txp'][k] for k in a['txp']},
       'sw_delta':(b['sw'][0]-a['sw'][0], b['sw'][1]-a['sw'][1]),
       't0':a['ts'],'t1':b['ts']}
    if sender and os.path.exists(sender):
        st=open(sender,errors='replace').read()
        m=re.search(r'HWPERF_SEND tag=\S+ packets=(\d+) payload_bytes=(\d+) total_payload_bytes=(\d+) elapsed_s=([\d.]+) pps=(\d+) mbps=([\d.]+)',st)
        if m: d['sender']=dict(packets=int(m.group(1)),payload=int(m.group(2)),payload_bytes=int(m.group(3)),elapsed=float(m.group(4)),pps=int(m.group(5)),mbps=float(m.group(6)))
        m=re.search(r'HWPERF_STATS tag=\S+ srcTxPkts=(\d+) srcTxB=(\d+) srcRxPkts=(\d+) dstRxPkts=(\d+) dstRxB=(\d+) dstTxPkts=(\d+)',st)
        if m: d['host_stats']=dict(srcTxPkts=int(m.group(1)),srcTxB=int(m.group(2)),dstRxPkts=int(m.group(4)),dstRxB=int(m.group(5)))
    return d
if __name__=='__main__':
    tags=sys.argv[1:] or ['hw-idle0','hw1','hw2','hw3']
    for tag in tags:
        raw=f'port/owrt-test/logs/hwperf-{tag}-raw.txt'; snd=f'port/owrt-test/logs/hwperf-{tag}-sender.txt'
        d=parse(raw,snd)
        print('====',tag); print(json.dumps(d,ensure_ascii=False,indent=1))
