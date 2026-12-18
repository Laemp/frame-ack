#!/usr/bin/env python3
"""Conditional one-way bounds using causal anchors and receiver-local monotonic timestamps.

No clock synchronization, no RTT/2, and no changes to the official ACK-based verdict.
The relative clock-rate envelope is an explicit assumption, not measured by this tool.
"""
from argparse import ArgumentParser
from array import array
import csv
from dataclasses import dataclass, field
import heapq
import json
from pathlib import Path

SCALE = 1_000_000
LIMIT_NS = 100_000


@dataclass
class Samples:
    send: array = field(default_factory=lambda: array('Q'))
    ack: array = field(default_factory=lambda: array('Q'))
    done: array = field(default_factory=lambda: array('Q'))

    def append(self, s, r, b):
        if not (0 < s <= r and b > 0):
            raise ValueError('missing or invalid timestamps')
        if self.send and (s < self.ack[-1] or b <= self.done[-1]):
            raise ValueError('noncausal sender events or nonmonotonic receiver clock')
        self.send.append(s)
        self.ack.append(r)
        self.done.append(b)


def load(path):
    meta = json.loads(path.with_suffix('.json').read_text(encoding='utf-8'))
    if meta.get('protocol_version') not in (2,3) or meta.get('receiver_clock') != 'CLOCK_MONOTONIC_RAW':
        raise ValueError('the run needs ArchLab v2/v3 raw receiver timestamps')
    if any(meta.get(k) for k in (
        'missing_acks', 'duplicate_acks', 'foreign_or_stale_acks', 'invalid_acks',
        'receiver_duplicates', 'receiver_errors'
    )) or not meta.get('duration_completed') or not meta.get('end_confirmed'):
        raise ValueError('incomplete or erroneous exchange; no timing conclusion')
    n = int(meta['cycles_sent'])
    if n < 1 or int(meta['cycles_completed']) != n or int(meta['limit_ns']) != LIMIT_NS:
        raise ValueError('invalid cycle count or limit')
    nodes = [int(x['id']) for x in meta['expected_peers']]
    if len(nodes) not in (1, 2) or len(set(nodes)) != len(nodes):
        raise ValueError('invalid receiver list')
    data = {node: Samples() for node in nodes}
    first_seq = None
    cur_seq = None
    cur_t0 = None
    seen = set()
    proof_counts = {'CONFIRMED': 0, 'VIOLATION': 0, 'UNCONFIRMED': 0}
    with path.open(encoding='utf-8', newline='') as f:
        for row in csv.DictReader(f):
            if int(row['run_id']) != int(meta['run_id']) or row['status'] != 'ACK':
                raise ValueError('unexpected run/status')
            seq = int(row['seq'])
            node = int(row['node_id'])
            s, r, b = (int(row[key]) for key in (
                't0_raw_ns', 'ack_raw_ns', 'done_receiver_raw_ns'))
            if r - s != int(row['upper_ns']):
                raise ValueError('inconsistent ACK interval')
            if cur_seq != seq:
                if cur_seq is not None and (seen != set(nodes) or seq != cur_seq + 1):
                    raise ValueError('missing/nonconsecutive cycle')
                if first_seq is None:
                    first_seq = seq
                cur_seq, cur_t0, seen = seq, s, set()
            if node not in data or node in seen or s != cur_t0:
                raise ValueError('duplicate/unexpected receiver or inconsistent sender')
            seen.add(node)
            proof_counts[row['timing_proof']] += 1
            data[node].append(s, r, b)
    if seen != set(nodes) or any(len(v.send) != n for v in data.values()):
        raise ValueError('missing/extra receiver records')
    if int(meta['ack_count']) != n*len(nodes) or proof_counts != {
        'CONFIRMED': int(meta['confirmed']),
        'VIOLATION': int(meta['definite_violations']),
        'UNCONFIRMED': int(meta['unconfirmed']),
    }:
        raise ValueError('CSV counts disagree with metadata')
    return meta, first_seq, data


def ceil_div(n, d):
    return -((-n)//d)


def conditional_bounds(samples, rate_ppm, margin_ns):
    """For each receiver completion, bound its time on sender's clock.

    Let x_i be the sender-clock value at receiver event i, with receiver time b_i.
    Causality gives s_i <= x_i <= r_i. Assume the rate ratio dA/dB stays within
    [1-p,1+p], so |(x_i-x_j)-(b_i-b_j)| <= p*|b_i-b_j|.
    Intersect all anchor intervals. Two running extrema in each time direction
    compute the exact intersection (up to outward rounding) in O(n).
    margin_ns widens each anchor interval for timestamp/metrology uncertainty.
    """
    if not 0 <= rate_ppm <= 100_000 or margin_ns < 0:
        raise ValueError('invalid analysis assumptions')
    s, r, b = samples.send, samples.ack, samples.done
    n = len(s)
    if not n or len(r) != n or len(b) != n:
        raise ValueError('empty/incomplete sample arrays')
    s0, b0 = s[0], b[0]
    slow, fast = SCALE-rate_ppm, SCALE+rate_ppm
    lo, hi = array('q'), array('q')
    low_intercept = high_intercept = None
    for i in range(n):
        x = b[i]-b0
        sn = (s[i]-s0)*SCALE
        rn = (r[i]-s0)*SCALE
        v_low, v_high = sn-slow*x, rn-fast*x
        low_intercept = v_low if low_intercept is None else max(low_intercept, v_low)
        high_intercept = v_high if high_intercept is None else min(high_intercept, v_high)
        lo.append(max(0, (low_intercept+slow*x-sn)//SCALE-margin_ns))
        hi.append(ceil_div(high_intercept+fast*x-sn, SCALE)+margin_ns)
    low_intercept = high_intercept = None
    for i in range(n-1, -1, -1):
        x = b[i]-b0
        sn = (s[i]-s0)*SCALE
        rn = (r[i]-s0)*SCALE
        v_low, v_high = sn-fast*x, rn-slow*x
        low_intercept = v_low if low_intercept is None else max(low_intercept, v_low)
        high_intercept = v_high if high_intercept is None else min(high_intercept, v_high)
        lo[i] = max(lo[i], (low_intercept+fast*x-sn)//SCALE-margin_ns, 0)
        hi[i] = min(hi[i], ceil_div(high_intercept+slow*x-sn, SCALE)+margin_ns)
    bad = sum(a > z for a,z in zip(lo,hi))
    if bad:
        raise ValueError(f'{bad} empty causal intervals: assumption/timestamps inconsistent; do not use bounds')
    return lo, hi


def counts(lo, hi):
    good = sum(v <= LIMIT_NS for v in hi)
    bad = sum(v > LIMIT_NS for v in lo)
    return good, bad, len(lo)-good-bad


def distribution(label, values):
    # Use nearest-rank quantiles, matching the original analyzer for P95/P99.
    n = len(values)
    v = sorted(values)
    return (f'{label:<30} min={v[0]/1000:.3f} mean={sum(v)/n/1000:.3f} '
            f'median={(v[(n-1)//2]+v[n//2])/2000:.3f} '
            f'P95={v[(95*n+99)//100-1]/1000:.3f} P99={v[(99*n+99)//100-1]/1000:.3f} '
            f'max={v[-1]/1000:.3f} us')


def rate_span(data, margin):
    s,r,b = data.send,data.ack,data.done
    d = b[-1]-b[0]
    if d == 0:
        return 'not enough elapsed time'
    lo = ((s[-1]-r[0]-2*margin)/d-1)*SCALE
    hi = ((r[-1]-s[0]+2*margin)/d-1)*SCALE
    return f'[{lo:.2f}, {hi:.2f}] ppm (run-average only, not an independent rate guarantee)'


def report(meta, first_seq, by_node, rate_ppm, margin, top):
    n = int(meta['cycles_sent'])
    orig_margin = int(meta['local_margin_ns'])
    lines = [
        f'ARCHLAB v{meta["protocol_version"]} PATH DIAGNOSTIC | run {meta["run_id"]}',
        f'Original result: {meta["result"]} (not modified).',
        f'Assumed relative A/B clock-rate envelope: +/-{rate_ppm} ppm ({rate_ppm/10000:g}%).',
        f'Interval margin: {margin} ns. Deadline: {LIMIT_NS/1000:g} us.',
        'Conditional bounds, not synchronized one-way measurements. Do not claim unconditional acceptance',
        'unless the rate/measurement assumptions have independent justification.',
    ]
    bounds = {}
    for node, data in by_node.items():
        lo, hi = conditional_bounds(data, rate_ppm, margin)
        bounds[node] = (lo,hi)
        ack = array('Q',(r-s for s,r in zip(data.send,data.ack)))
        good,bad,unknown = counts(lo,hi)
        unresolved = rescued = unresolved_bad = still = 0
        for i,u in enumerate(ack):
            if u+orig_margin > LIMIT_NS:
                unresolved += 1
                if hi[i] <= LIMIT_NS:
                    rescued += 1
                elif lo[i] > LIMIT_NS:
                    unresolved_bad += 1
                else:
                    still += 1
        lines.extend([
            '', f'PC{node}: {n} data packets; mean relative rate bounds: {rate_span(data, margin)}',
            distribution('ACK round-trip bound U',ack),
            distribution('Forward lower bound',lo),
            distribution('Forward upper bound',hi),
            f'Conditional <=100 us: {good}/{n}; conditional >100 us: {bad}; unresolved: {unknown}',
            f'Original ACK-only unresolved: {unresolved}; conditional <=100: {rescued}; '
            f'conditional >100: {unresolved_bad}; still unresolved: {still}',
            'Largest ACK spikes (us; forward interval includes computation):',
            '         seq      ACK U     forward lower..upper',
        ])
        for i in heapq.nlargest(top, range(n), key=ack.__getitem__):
            lines.append(f'{first_seq+i:>12} {ack[i]/1000:>10.3f}     [{lo[i]/1000:.3f}, {hi[i]/1000:.3f}]')
    if len(bounds)==1:
        worst_lo,worst_hi = next(iter(bounds.values()))
    else:
        entries = list(bounds.values())
        worst_lo = array('q', (max(a,b) for a,b in zip(entries[0][0],entries[1][0])))
        worst_hi = array('q', (max(a,b) for a,b in zip(entries[0][1],entries[1][1])))
    good,bad,unknown = counts(worst_lo,worst_hi)
    lines += [
        '', 'Worst receiver in each cycle (max of receiver completion delays):',
        distribution('Forward lower bound',worst_lo),
        distribution('Forward upper bound',worst_hi),
        f'Conditional cycles <=100 us: {good}; >100 us: {bad}; unresolved: {unknown}',
        'This diagnostic never replaces or rewrites the original protocol/timing verdict.',
    ]
    if meta['duration_s'] != 300 or meta['multicast_loop'] or len(by_node) != 2:
        lines.append('INTERMEDIATE ONLY: not the final physical three-PC 300 s test.')
    return '\n'.join(lines)+'\n'


def main():
    p = ArgumentParser(description=__doc__)
    p.add_argument('csv',type=Path)
    p.add_argument('--rate-ppm',type=int,default=10000,
                   help='assumed maximum relative rate difference in ppm (exploratory default: 1%%)')
    p.add_argument('--margin-ns',type=int,default=2000,help='assumed diagnostic timing margin')
    p.add_argument('--top',type=int,default=8)
    args = p.parse_args()
    try:
        if not (0 <= args.rate_ppm <= 100000 and 0 <= args.margin_ns <= 100000 and 0 <= args.top <= 100):
            raise ValueError('argument outside supported range')
        meta,seq,data = load(args.csv)
        margin = max(args.margin_ns,int(meta['local_margin_ns']))
        result = report(meta,seq,data,args.rate_ppm,margin,args.top)
        dest = args.csv.with_suffix('.paths.txt')
        dest.write_text(result,encoding='utf-8')
        print(result,end='')
        print('Path report:',dest)
    except (OSError, ValueError, KeyError, TypeError, OverflowError) as e:
        p.exit(2,f'Cannot analyze paths: {e}\n')


if __name__ == '__main__':
    main()
