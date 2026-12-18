#!/usr/bin/env python3
"""Analyze measured CSV and produce a dependency-free SVG histogram and text summary."""
import argparse
from array import array
from bisect import bisect_left
import csv
import json
import math
from pathlib import Path
from xml.sax.saxutils import escape

EDGES_US = (25, 50, 75, 100, 125, 150, 200, 300, 500, 1000)
EDGES_NS = tuple(x*1000 for x in EDGES_US)
LABELS = ['<=25'] + [f'{a}-{b}' for a,b in zip(EDGES_US, EDGES_US[1:])] + ['>1000']
LIMIT_NS = 100000


def stats(values):
    if not values:
        return None
    n = len(values)
    ordered = sorted(values)
    med = (ordered[(n-1)//2]+ordered[n//2])/2
    result = {
        'count': n, 'min': ordered[0]/1000, 'mean': sum(values)/n/1000,
        'median': med/1000, 'p95': ordered[math.ceil(n*.95)-1]/1000,
        'p99': ordered[math.ceil(n*.99)-1]/1000, 'max': ordered[-1]/1000,
        'over': n-bisect_left(ordered, LIMIT_NS+1),
    }
    bins = [0] * len(LABELS)
    for v in values:
        bins[bisect_left(EDGES_NS, v)] += 1
    result['bins'] = bins
    return result


def load(path, meta):
    nodes = [int(p['id']) for p in meta['expected_peers']]
    if not nodes or len(set(nodes)) != len(nodes):
        raise ValueError('invalid expected_peers in metadata')
    upper = {n: array('Q') for n in nodes}
    direct = {n: array('Q') for n in nodes}
    worst_upper, worst_direct = array('Q'), array('Q')
    group = {}; last_seq = None; group_count = 0; rows = 0; missing = 0; malformed = []
    proof_counts = {'CONFIRMED':0, 'VIOLATION':0, 'UNCONFIRMED':0}
    def finish_group():
        nonlocal group_count
        if not group:
            return
        group_count += 1
        if set(group) != set(nodes):
            malformed.append(f'seq {last_seq}: absent receiver row')
        if set(group)==set(nodes) and all(v[0] is not None for v in group.values()):
            worst_upper.append(max(v[0] for v in group.values()))
        if set(group)==set(nodes) and all(v[1] is not None for v in group.values()):
            worst_direct.append(max(v[1] for v in group.values()))
        group.clear()
    with path.open(newline='', encoding='utf-8') as file:
        for row in csv.DictReader(file):
            rows += 1
            if int(row['run_id']) != int(meta['run_id']):
                raise ValueError('CSV and metadata belong to different runs')
            n, seq = int(row['node_id']), int(row['seq'])
            if n not in upper:
                raise ValueError(f'unexpected receiver {n}')
            if last_seq is None or seq != last_seq:
                finish_group()
                if last_seq is not None and seq != last_seq+1:
                    malformed.append(f'nonconsecutive seq: {last_seq} -> {seq}')
                last_seq = seq
            if n in group:
                malformed.append(f'duplicate CSV row for seq {seq}, node {n}')
            proof = row['timing_proof']
            if proof not in proof_counts:
                raise ValueError(f'unknown timing proof: {proof}')
            proof_counts[proof] += 1
            u = l = None
            if row['status']=='ACK':
                u = int(row['upper_ns'])
                if u<0 or int(row['ack_raw_ns'])-int(row['t0_raw_ns'])!=u:
                    raise ValueError(f'inconsistent ACK timestamps for seq {seq}')
                upper[n].append(u)
                if row['one_way_ns']:
                    l = int(row['one_way_ns'])
                    if l<0 or meta['clock_mode']!='common' or int(row['done_common_ns'])-int(row['t0_common_ns'])!=l:
                        raise ValueError(f'inconsistent common timestamps for seq {seq}')
                    direct[n].append(l)
            elif row['status']=='MISSING':
                missing += 1
            else:
                raise ValueError(f'unknown CSV status: {row["status"]}')
            group[n]=(u,l)
    finish_group()
    if rows != meta['cycles_sent']*len(nodes) or group_count!=meta['cycles_sent']:
        malformed.append('row/cycle count differs from metadata')
    if missing!=meta['missing_acks']:
        malformed.append('missing-ACK count differs from metadata')
    if proof_counts['CONFIRMED']!=meta['confirmed'] or proof_counts['VIOLATION']!=meta['definite_violations']:
        malformed.append('timing-proof counts differ from metadata')
    panels = []
    for n in nodes:
        panels.append((f'PC{n} - ACK upper bound U', stats(upper[n])))
    panels.append(('Worst receiver - ACK upper bound max(U)', stats(worst_upper)))
    if meta['clock_mode']=='common':
        for n in nodes:
            panels.append((f'PC{n} - measured one-way L', stats(direct[n])))
        panels.append(('Worst receiver - measured max(L)', stats(worst_direct)))
    return panels, rows, missing, proof_counts, malformed


def summary(meta, panels, rows, missing, proof, warnings):
    lines = [
        f'Run {meta["run_id"]}  |  {meta["result"]}  |  {meta["reason"]}',
        f'Topology: {len(meta["expected_peers"])+1} nodes; ' + ('LOOPBACK (not physical)' if meta['multicast_loop'] else 'physical-mode configuration (verify hardware separately)'),
        f'Configured {meta["duration_s"]} s; measured {meta["elapsed_ns"]/1e9:.3f} s; warmup {meta["warmup_completed"]}/{meta["warmup_sent"]}',
        f'Frame {meta["frame_bytes"]} B; transport {meta.get("transport","udp")}; application {meta.get("app_bytes",meta["udp_payload_bytes"])} B; cutoff {meta["limit_ns"]/1000:.0f} us',
        f'Sent {meta["cycles_sent"]}; completed {meta["cycles_completed"]}; rate {meta["rate_packets_per_s"]:.2f} packets/s',
        f'CSV rows {rows}; missing ACK {missing}; duplicate ACK {meta["duplicate_acks"]}; stale/foreign {meta["foreign_or_stale_acks"]}; invalid {meta["invalid_acks"]}',
        f'Receiver duplicate data {meta["receiver_duplicates"]}; receiver errors {meta["receiver_errors"]}; END ACK {meta["end_acks"]}',
        f'Proof: {proof}; local timing margin {meta["local_margin_ns"]/1000:g} us; common-clock error bound {meta["clock_error_ns"]/1000:g} us',
        'ACK bound includes the return path. U > 100 us alone does NOT prove a forward deadline violation.',
    ]
    if meta.get('site')=='home':
        lines.append("HOME REHEARSAL. 2 physical hosts, 3 adapters and 3 processes.")
    if meta.get('site')=='home' or meta['duration_s']!=300 or meta['multicast_loop'] or len(meta['expected_peers'])!=2:
        lines.append('INTERMEDIATE ONLY: not final physical three-PC acceptance.')
    if meta['clock_mode']=='common':
        lines.append('Common-time results are valid only with externally verified synchronization and error bound for the whole run.')
    if warnings:
        lines.extend(['INCONSISTENT RECORDS: do not accept this run.']+[f'  {w}' for w in warnings[:20]])
    lines += ['', 'Latency (us)                 count       min       mean     median        P95        P99        max     >100us']
    for name, s in panels:
        if s is None:
            lines.append(f'{name}: no valid measurements'); continue
        lines.append(f'{name:<31} {s["count"]:>9} {s["min"]:>9.3f} {s["mean"]:>10.3f} {s["median"]:>10.3f} {s["p95"]:>10.3f} {s["p99"]:>10.3f} {s["max"]:>10.3f} {s["over"]:>10}')
    for name, s in panels:
        if s is None or not name.startswith('Worst'):
            continue
        lines += ['', name + ' - histogram (us):']
        largest=max(s['bins'])
        for label, count in zip(LABELS,s['bins']):
            bar='#'*max(1,round(count/largest*36)) if count else ''
            lines.append(f'{label:>12} {count:>10}  {100*count/s["count"]:>6.2f}%  {bar}')
    return '\n'.join(lines)+'\n'


def write_svg(path, meta, panels):
    width=1120; panel_h=295; height=110+len(panels)*panel_h
    parts=[f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" viewBox="0 0 {width} {height}">',
        f'<rect width="{width}" height="{height}" fill="#fff"/>',
        '<g font-family="Arial,DejaVu Sans,sans-serif" fill="#17212b">']
    def text(x,y,s,size=14,bold=False,anchor='start',color='#17212b'):
        parts.append(f'<text x="{x}" y="{y}" font-size="{size}" font-weight="{"bold" if bold else "normal"}" text-anchor="{anchor}" fill="{color}">{escape(str(s))}</text>')
    text(30,35,'ArchLab - latency distribution',23,True)
    text(30,60,f'Run {meta["run_id"]} | {meta.get("transport","udp")} | {meta["result"]} | {meta["duration_s"]} s | {meta["cycles_sent"]:,} data packets',14)
    text(30,82,'Each bin counts actual samples. ACK upper bound is not one-way latency. Dashed line: 100 us threshold.',13,color='#475569')
    left,plot_w=90,1000; cell=plot_w/len(LABELS); chart_h=145
    for i,(name,s) in enumerate(panels):
        y=110+i*panel_h
        parts.append(f'<rect x="20" y="{y}" width="1080" height="{panel_h-12}" rx="7" fill="#f8fafc" stroke="#dbe3ea"/>')
        text(35,y+30,name,17,True)
        if not s:
            text(35,y+62,'No valid measurements.',14,color='#a16207');continue
        text(35,y+54,f'n={s["count"]:,} | median {s["median"]:.2f} us | P95 {s["p95"]:.2f} us | P99 {s["p99"]:.2f} us | max {s["max"]:.2f} us | above 100 us: {s["over"]:,}',13)
        top=y+75; baseline=top+chart_h; peak=max(s['bins'])
        for frac in (0,.5,1):
            gy=baseline-chart_h*frac
            parts.append(f'<line x1="{left}" y1="{gy:.2f}" x2="{left+plot_w}" y2="{gy:.2f}" stroke="#d1d9e0"/>')
            text(left-7,gy+4,f'{round(peak*frac):,}',10,anchor='end',color='#475569')
        for j,(label,n) in enumerate(zip(LABELS,s['bins'])):
            x=left+j*cell+5; bw=cell-10; bh=chart_h*n/peak; col='#0f766e' if j<=3 else '#b45309'
            if n:parts.append(f'<rect x="{x:.2f}" y="{baseline-max(1,bh):.2f}" width="{bw:.2f}" height="{max(1,bh):.2f}" fill="{col}"/>')
            text(x+bw/2,baseline+15,label,10,anchor='middle')
            if n: text(x+bw/2,max(top+12,baseline-bh-4),f'{n:,}',9,anchor='middle',color='#334155')
        threshold=left+cell*4
        parts.append(f'<line x1="{threshold:.2f}" y1="{top-6}" x2="{threshold:.2f}" y2="{baseline}" stroke="#b91c1c" stroke-width="1.5" stroke-dasharray="5 4"/>')
        text(threshold+4,top+12,'100 us',11,color='#b91c1c')
        text(left,baseline+33,'Latency, us',11,color='#475569')
    parts.append('</g></svg>')
    path.write_text('\n'.join(parts),encoding='utf-8')


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('csv',type=Path); args=p.parse_args()
    path=args.csv; meta=json.loads(path.with_suffix('.json').read_text(encoding='utf-8'))
    panels,rows,missing,proof,warnings=load(path,meta)
    report=summary(meta,panels,rows,missing,proof,warnings)
    path.with_suffix('.summary.txt').write_text(report,encoding='utf-8')
    write_svg(path.with_suffix('.svg'),meta,panels)
    print(report,end='')
    print('Histogram:',path.with_suffix('.svg'))
    print('Summary:',path.with_suffix('.summary.txt'))
    if warnings:raise SystemExit(2)
if __name__=='__main__':main()
