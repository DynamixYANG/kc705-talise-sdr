import json,sys,statistics as st
f=sys.argv[1]; L=[json.loads(l) for l in open(f)]; L=[x for x in L if x.get('tx_underflows') is not None]
m=[x['orx_msps'] for x in L if x['t']>12 and x.get('orx_msps')]
def steps(k):
    r=[];p=L[0][k]
    for x in L[1:]:
        if x[k]!=p: r.append((x['t'],x[k]-p)); p=x[k]
    return r
x=L[-1]; ev=[y['evm_db'] for y in L if y.get('evm_db') is not None]
print('orx min/mean/max %.2f/%.2f/%.2f'%(min(m),st.mean(m),max(m)),'| uf',L[0]['tx_underflows'],'->',x['tx_underflows'],steps('tx_underflows')[:6],'| of',L[0]['orx_overflows'],'->',x['orx_overflows'],steps('orx_overflows')[:6])
print({k:x.get(k) for k in ('t','pkts_checked','ok','bad','lost','ber','evm_db','evm_med','orx_dbfs','net_mbps','gross_mbps')}, 'evm min/med/max',min(ev),round(st.median(ev),2),max(ev))
