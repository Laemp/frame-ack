#!/usr/bin/env python3
"""Validate and render the bounded-memory results from one or two receivers."""
import csv
import json
import sys
from pathlib import Path
from xml.sax.saxutils import escape

EDGES = (25, 50, 75, 100, 125, 150, 200, 300, 500, 1000)
BINS = ['b' + str(k) for k in EDGES] + ['above1000']
LABELS = ['0-25'] + [f'{x}-{y}' for x, y in zip(EDGES, EDGES[1:])] + ['>1000']


def check(ok, what):
    if not ok:
        raise ValueError(what)


def read(path):
    m = json.loads(path.read_text(encoding='utf8'))
    with path.with_suffix('.hist.csv').open(encoding='utf8', newline='') as f:
        return validate(m,f)

def validate(m, f):
    check(m['summary_only'] and m['clock_mode'] == 'ack' and m['limit_ns'] == 100000
          and m['frame_bytes'] == 2048, 'Expected an ArchLab summary with 2048 B DATA and a 100 us limit')
    ids = [x['id'] for x in m['expected_peers']]
    check(ids in ([2], [3], [2, 3], [3, 2]), 'Expected one or two distinct receiver IDs')
    check(m['transport'] in ('udp', 'l2', 'l2-bypass') and m['ack_frame_bytes'] in (118, 64),
          'Unknown transport or ACK size')
    rows = [{k: int(v) for k, v in row.items()} for row in csv.DictReader(f)]
    check([r['node_id'] for r in rows] == ids + [0], 'Receiver IDs do not match the metadata')
    n, k = m['cycles_sent'], len(ids)
    for r in rows:
        r['bins'] = [r[t] for t in BINS]
        check(r['run_id'] == m['run_id'] and sum(r['bins']) == r['count'] and min(r['bins']) >= 0,
              'Run ID or histogram counts do not match')
        check(0 <= r['confirmed'] <= sum(r['bins'][:4]) and sum(r['bins'][4:]) == r['over_100us'],
              'Inconsistent threshold counts')
        check(0 <= r['count'] <= n and (r['count'] == 0 or 1 <= r['peak_seq'] <= m['warmup_sent'] + n),
              'Invalid sample count or peak sequence')
        if r['count']:
            peak_bin = sum(r['peak_ns'] > edge * 1000 for edge in EDGES)
            check(r['bins'][peak_bin] and not any(r['bins'][peak_bin+1:]), 'Peak lies outside the last occupied bin')
    peers, w = rows[:-1], rows[-1]
    def total(name):
        return sum(p[name] for p in peers)
    check(total('count') == m['ack_count'] == k*n-m['missing_acks'], 'ACK count mismatch')
    check(total('confirmed') == m['confirmed'] == m['ack_count']-m['unconfirmed'], 'Proof totals do not match')
    check(total('over_100us') == m['over_upper_limit'] and m['max_upper_ns'] == max(p['peak_ns'] for p in peers),
          'Peak or upper-bound total mismatch')
    check(m['cycles_completed'] <= w['count'] <= min(p['count'] for p in peers) and
          w['confirmed'] <= min(p['confirmed'] for p in peers), 'Invalid cycle totals')
    if k == 1:
        check(all(w[t] == peers[0][t] for t in ('count','confirmed','peak_ns','peak_seq','bins')),
              'Single-receiver and cycle results differ')
    if m['result'] != 'FAIL_PROTOCOL_OR_INCOMPLETE':
        check(m['duration_completed'] and m['end_confirmed'] and m['end_acks'] == k and
              w['count'] == n == m['cycles_completed'] and n > 0 and m['elapsed_ns'] >= m['duration_s']*10**9
              and w['peak_ns'] == m['max_upper_ns'] and
              not any(m[t] for t in ['duplicate_acks','receiver_errors','receiver_duplicates','invalid_acks',
                                    'foreign_or_stale_acks','missing_acks']), 'Protocol error in completed run')
        check(m['result'] == ('PASS_BOUND' if w['confirmed'] == n else 'NOT_CONFIRMED'),
              'Timing verdict inconsistent with cycle counts')
        check(w['confirmed'] >= total('confirmed')-(k-1)*n and
              max(p['over_100us'] for p in peers) <= w['over_100us'] <= total('over_100us'),
              'Inconsistent cycle counts')
    return m, rows


def context(m):
    if m['multicast_loop']:
        return 'Local UDP loopback test on one host'
    if m['site'] == 'home':
        return 'Two-host rehearsal with three roles'
    if len(m['expected_peers']) == 1:
        return 'Two-node diagnostic run'
    if not m['duration_s']:
        return 'Manually stopped diagnostic run'
    if m['duration_s'] > 300:
        return f"Extended three-role run of {m['duration_s']} s. The standard test is 300 s."
    if m['duration_s'] < 300:
        return 'Short three-role diagnostic run'
    return '300 s test with two receivers. Verify the physical setup separately.'


def generate(path):
    m, rows = read(path)
    w, n, k = rows[-1], m['cycles_sent'], len(rows)-1
    panels = rows if k == 2 else rows[:1]
    h = 373 + len(panels)*245
    navy, muted, teal, amber = '#14354c', '#456478', '#087869', '#ab481a'
    svg = [f'<svg xmlns="http://www.w3.org/2000/svg" width="1240" height="{h}" viewBox="0 0 1240 {h}">',
           '<g font-family="DejaVu Sans, Arial, sans-serif">']
    def text(x, y, value, size=15, color=navy, bold=False, align='start'):
        svg.append(f'<text x="{x}" y="{y}" font-size="{size}" fill="{color}" font-weight="{700 if bold else 400}" '
                   f'text-anchor="{align}">{escape(str(value))}</text>')
    def box(x,y,width,height,fill,r=0):
        svg.append(f'<rect x="{x}" y="{y}" width="{width}" height="{height}" fill="{fill}" rx="{r}"/>')
    box(0,0,1240,h,'#f0f5f8')
    box(0,0,1240,102,navy)
    head = f"ArchLab   /   {m['transport'].upper()}   /   DATA 2048 B   /   ACK {m['ack_frame_bytes']} B   /   {m['elapsed_ns']/1e9:.3f} s"
    text(36,44,head,24,'white',True)
    text(1204,43,m['result'],21,'#95f2d9' if m['result']=='PASS_BOUND' else '#ffc89f',True,'end')
    text(36,77,context(m),16,'#d0e0e9')
    text(1204,77,f"Run {m['run_id']}",15,'#d0e0e9',False,'end')
    pct = f"{100*w['confirmed']/n:.2f}%" if n else "n/a"
    stats = [
        ('Cycles completed',f"{m['cycles_completed']:,} / {n:,}",f"{m['rate_packets_per_s']:,.2f} cycles/s"),
        ('Confirmed within 100 us',pct,f"{w['confirmed']:,} cycles with a {m['local_margin_ns']/1e3:g} us margin"),
        ('Maximum time to last ACK',f"{w['peak_ns']/1e3:.3f} us" if w['count'] else 'n/a',
         f"Sequence {w['peak_seq']:,}" if w['count'] else 'No complete cycle')]
    lines = [head+' | '+m['result'],context(m),f"Run {m['run_id']} | {m['reason']}"]
    for i,(label,val,detail) in enumerate(stats):
        x=28+400*i
        box(x,121,384,112,'white',10)
        text(x+18,149,label,15,muted,True)
        text(x+18,186,val,26,teal if i==1 else navy,True)
        text(x+18,215,detail,15,muted)
        lines.append(f'{label}  {val}  |  {detail}')
    details = (f"ACKs {m['ack_count']:,}    |    Missing {m['missing_acks']:,}    |    END {m['end_acks']}/{k}"
               f"    |    Cycles without proof {n-w['confirmed']:,}    |    Last ACK above 100 us {w['over_100us']:,}")
    text(38,266,details,16,navy,True)
    lines.append(details)
    if m.get('cycle_p50_us_ceil'):
        lines.append('Last ACK percentiles rounded up to 0.1 us  ' +
                     '  |  '.join(f"{name} {m[key]} us" for name,key in
                                  [('P50','cycle_p50_us_ceil'),('P99','cycle_p99_us_ceil'),('P99.9','cycle_p999_us_ceil')]))
    for i,r in enumerate(panels):
        y=285+i*245
        title = f"PC{r['node_id']}   /   Time to ACK (us)" if r['node_id'] else 'Last ACK per cycle (us)'
        peak = f"{r['peak_ns']/1e3:.3f} us" if r['count'] else 'n/a'
        subtitle = f"Samples {r['count']:,}    |    Above 100 us {r['over_100us']:,}    |    Maximum {peak}"
        box(28,y,1184,229,'white',11)
        text(50,y+35,title,19,navy,True)
        text(1188,y+35,subtitle,15,muted,False,'end')
        lines.extend(['',title+'   '+subtitle])
        top = max(r['bins']) or 1
        for j,(name,count) in enumerate(zip(LABELS,r['bins'])):
            x = 47+j*105
            ht = max(1,int(111*count/top)) if count else 0
            col = teal if j<=3 else amber
            box(x,y+182-ht,96,ht,col,2)
            text(x+48,y+173-ht,f'{count:,}',13,col,True,'middle')
            text(x+48,y+207,name,14,navy,False,'middle')
            lines.append(f"{name:>10} us  {count:>11,}")
    for i,note in enumerate([
            'Bins include their right edge. Nonzero bars have a minimum height of 1 px. Each panel uses its own scale.',
            'ACK times include the return path. A late ACK alone cannot prove a late computation. The full test requires three PCs for 300 s.']):
        text(36,h-59+31*i,note,15,muted)
        lines.append(note)
    svg.append('</g></svg>')
    path.with_suffix('.svg').write_text('\n'.join(svg)+'\n',encoding='ascii')
    result='\n'.join(lines)+'\n'
    path.with_suffix('.summary.txt').write_text(result,encoding='ascii',errors='backslashreplace')
    return result


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit('Usage: python3 tools/report.py results/pc1-.../run_....json')
    try:
        print(generate(Path(sys.argv[1])),end='')
    except (OSError,ValueError,KeyError,TypeError,csv.Error) as e:
        sys.exit('Report error: '+str(e))
