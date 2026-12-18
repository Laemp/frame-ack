#!/usr/bin/env python3
"""Read precisely the sender logs emitted by the v3 suite, with no glob of old CSVs."""
from array import array
import argparse
import csv
import json
from pathlib import Path
from statistics import median

PLAN = [('udp', False), ('udp', True), ('l2', True), ('l2-bypass', True)]


def percentile(items, n, denom=100):
    return items[(len(items)*n + denom - 1)//denom - 1]


def summarize(path):
    meta = json.loads(path.with_suffix('.json').read_text())
    if (meta.get('protocol_version') != 3 or meta.get('clock_mode') != 'ack'
            or meta.get('limit_ns') != 100000 or meta.get('frame_bytes') != 2048
            or meta.get('ack_frame_bytes') != 118 or meta.get('app_bytes') != 2002
            or meta.get('result') not in ('NOT_CONFIRMED', 'PASS_BOUND')
            or not meta.get('duration_completed') or not meta.get('end_confirmed')
            or meta.get('cycles_sent') != meta.get('cycles_completed')
            or any(meta[k] for k in ('missing_acks', 'duplicate_acks', 'invalid_acks',
                                     'foreign_or_stale_acks','receiver_errors','receiver_duplicates'))):
        raise ValueError(f'{path}: incomplete test or incompatible metadata')
    peers = {p['id'] for p in meta['expected_peers']}
    margin = meta['local_margin_ns']
    if not 0 <= margin <= 100000 or len(peers) not in (1,2):
        raise ValueError(f'{path}: timing margin or peer list')
    # Make a single summary per barrier. Never add two receiver times.
    tx, app, gaps, ack = (array('Q') for _ in range(4))
    seen = set()
    previous_ack = None
    confirmed = 0
    worst_seq = max_u = 0
    seq0 = meta['warmup_completed'] + 1
    with path.open(newline='') as f:
        for row in csv.DictReader(f):
            seq, node, s, r, u, sub, local = (
                int(row[k]) for k in ('seq','node_id','t0_raw_ns','ack_raw_ns',
                                      'upper_ns','tx_return_raw_ns','rx_app_ns'))
            if (node not in peers or node in seen or seq != seq0+len(ack)
                    or int(row['run_id'])!=meta['run_id'] or row['status']!='ACK'
                    or not s<=sub<=r or r-s!=u or local<0 or int(row['processed'])!=seq
                    or int(row['done_receiver_raw_ns'])<=0):
                raise ValueError(f'{path}: inconsistent timing or node at seq {seq}')
            proof = 'CONFIRMED' if u+margin<=100000 else 'UNCONFIRMED'
            if row['timing_proof'] != proof:
                raise ValueError(f'{path}: inconsistent proof at seq {seq}')
            confirmed += int(proof=='CONFIRMED')
            if not seen:
                t0, submitted = s, sub
                end = longest_app = 0
                if previous_ack is not None:
                    if s<previous_ack:
                        raise ValueError(f'{path}: data sent before previous barrier')
                    gaps.append(s-previous_ack)
            if (s,sub)!=(t0,submitted):
                raise ValueError(f'{path}: inconsistent send time')
            seen.add(node)
            end = max(end,r)
            longest_app = max(longest_app,local)
            if seen==peers:
                previous_ack = end
                tx.append(sub-s)
                app.append(longest_app)
                ack.append(end-s)
                if end-s>max_u:
                    max_u,worst_seq = end-s,seq
                seen.clear()
    if (seen or not ack or len(ack)!=meta['cycles_sent'] or confirmed!=meta['confirmed']
            or meta['ack_count']!=len(ack)*len(peers) or max_u!=meta['max_upper_ns']
            or confirmed + meta['unconfirmed'] != meta['ack_count']):
        raise ValueError(f'{path}: mismatch between CSV and JSON')
    ordered = sorted(ack)
    ok = sum(u+margin<=100000 for u in ack)
    stats = dict(count=len(ack), ok=ok, p50=median(ordered)/1000,
                 p99=percentile(ordered,99)/1000, p999=percentile(ordered,999,1000)/1000,
                 maximum=ordered[-1]/1000, worst=worst_seq)
    for k,v in [('tx',tx),('app',app),('gap',gaps)]:
        ordered=sorted(v)
        for tag,q in [('50',50),('99',99),('max',100)]:
            stats[k+tag]=percentile(ordered,q)/1000 if ordered else float('nan')
    return meta,stats


def compare(log):
    text=log.read_text(errors='replace')
    samples=[line.split(' ',2)[1:] for line in text.splitlines() if line.startswith('SAMPLE ')]
    if not samples:
        raise ValueError('no completed runs in this sender log')
    out=['ArchLab v3 | diagnostics | microseconds | U = send to last ACK',
         ' # mode         CPU    cycles    U50     U99   U99.9     max    proof%   TX99  APP99  GAP99']
    details=[]
    plan=PLAN+PLAN[::-1]
    reference=None
    known=set()
    pin=None
    for i,(cpu,path) in enumerate(samples,1):
        p=Path(path)
        if not p.is_absolute(): p=log.parent/p.name
        m,s=summarize(p)
        cpu=int(cpu)
        if cpu>=0 and pin is None: pin=cpu
        signature = [m[k] for k in ('local_ip','expected_peers','local_margin_ns','duration_s',
                                     'group','wait_mode','warmup_completed','multicast_loop')]
        if reference is None: reference=signature
        if (m.get('multicast_loop') or reference!=signature or m['run_id'] in known
                or i>len(plan) or (m['transport'],cpu>=0)!=plan[i-1]
                or cpu not in (-1,pin)):
            raise ValueError('unexpected or mixed physical suite')
        known.add(m['run_id'])
        name=m['transport']
        label=str(cpu) if cpu>=0 else 'free'
        out.append(f"{i:2} {name:12} {label:4} {s['count']:8} {s['p50']:7.2f} {s['p99']:7.2f} "
                   f"{s['p999']:7.2f} {s['maximum']:7.2f} {100*s['ok']/s['count']:8.3f} "
                   f"{s['tx99']:6.2f} {s['app99']:6.2f} {s['gap99']:6.2f}")
        details.append(f"{i} {p.name}  confirmed={s['ok']}/{s['count']} worst_seq={s['worst']} "
                       f"max TX={s['txmax']:.3f} APP={s['appmax']:.3f} GAP={s['gapmax']:.3f}")
    complete=len(samples)==len(plan) and 'SUITE COMPLETE' in text
    out.extend(['TX: send call interval. APP: observed RX to computation. GAP: last ACK to next send.',
                'TX, APP and GAP have separate distributions. Do not sum percentiles or divide U by two.',
                f"proof%: cycles with all U + {reference[2]/1000:g} us <= 100 us. Unknown is not a proven miss.",
                'Diagnostic series complete.' if complete else 'INCOMPLETE series. No transport comparison verdict.'])
    log.with_suffix('.comparison.txt').write_text('\n'.join(out+['']+details)+'\n')
    print('\n'.join(out))
    print('Details:',log.with_suffix('.comparison.txt'))
    return complete


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log',type=Path)
    args=parser.parse_args()
    try:
        if not compare(args.log):
            raise SystemExit(2)
    except (OSError,ValueError,KeyError,TypeError,OverflowError) as e:
        parser.exit(2,f'Cannot compare: {e}\n')
