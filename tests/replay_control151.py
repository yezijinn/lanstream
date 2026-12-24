"""Offline replay, no mouse output, no network. Run beside audit_mixed.py."""
from pathlib import Path
import json,math,sys
from audit_mixed import audit

def percentile(values):
    return sorted(values)[math.ceil(len(values)*.95)-1]

def verify(rows, packets, clocks, segments):
    if len(rows)!=64 or len({x['usb']['sequence'] for x in rows})!=64:
        raise ValueError('incomplete or repeated command')
    start,end=clocks
    slope=(end[2]-start[2])/(end[1]-start[1])
    if abs(slope*rows[0]['hz']-1e6)>200:
        raise ValueError('unstable clock')
    def wall(q):
        return start[2]+(q-start[1])*slope
    values=[]
    for i,row in enumerate(rows):
        usb=row['usb']
        step=(2,4,8,12)[i//2%4]*(-1 if i%2 else 1)
        expected=(0,step) if i//8%2 else (step,0)
        if (usb['dx'],usb['dy'])!=expected or not row['result']['sent']:
            raise ValueError('wrong movement')
        if not (row['startQpc']<=row['entryQpc']<=row['beginQpc']<=row['sendQpc']<=row['hidQpc']):
            raise ValueError('PC event order')
        if not (0<row['phonePeekNs']<=row['phoneFirstNs']<=row['phoneDispatchNs']<=usb['offeredNs']<=usb['writeNs']<=usb['usbBeginNs']<=usb['returnNs']):
            raise ValueError('phone event order')
        if usb['ackNs']<usb['usbBeginNs']:
            raise ValueError('missing or invalid confirmation')
        hits=[x for x in packets if wall(row['sendQpc'])<=x[0]<=wall(row['headersQpc'])]
        if len(hits)!=segments or any(a[1]!=b[1] or (a[2]+a[3])%2**32!=b[2] for a,b in zip(hits,hits[1:])):
            raise ValueError('unexpected TCP segment count or sequence')
        values.append(((row['hidQpc']-row['startQpc'])*1000/row['hz'],
                       (hits[0][0]-wall(row['sendQpc']))/1000,
                       (usb['usbBeginNs']-row['phonePeekNs'])/1e6,
                       (usb['ackNs']-usb['usbBeginNs'])/1e6))
    return values

def replay(root):
    def read(name):
        return json.loads((root/(name+'.json')).read_text('utf-8-sig'))
    for tag,letters,segments in [('oldnic151','abcd',2),('newnic151','abcd',1),('nic151','nopq',1)]:
        values=[]
        for k in letters:
            values+=verify(*(read(tag+k+suffix) for suffix in ['trace','nic','wall']),segments)
        print(tag,letters,len(values),'P95 ms (HID, send-NIC, phone-USB, ACK)',*[round(percentile(x),4) for x in zip(*values)])
    for tag in ('signed151','back151'):
        for fps in (165,200,240):
            label=f'{tag}_{fps}'
            n,mean,p95,peak,*rest=audit(read(label))
            print(label,n,round(mean,3),round(p95,3),peak)
if __name__=='__main__':
    replay(Path(sys.argv[1]) if len(sys.argv)>1 else Path(__file__).resolve().parent)
