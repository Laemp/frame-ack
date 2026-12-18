#!/usr/bin/env python3
"""Show the latest summary or a complete PC1 report. No archive extraction."""
import argparse
import csv
import io
import json
from pathlib import Path
import sys
import tarfile
import report
import verify

def render(meta, rows):
    run=int(meta['run_id'])
    result=meta['result']
    if result not in ('PASS_BOUND','NOT_CONFIRMED','FAIL_PROTOCOL_OR_INCOMPLETE','FAIL_LATENCY'):
        raise ValueError('invalid result')
    print(f"\nRun {run} | {meta['elapsed_ns']/1e9:.3f} s | {result}")
    print("ACK histogram (us) | right edge included | bars show last ACK per cycle")
    nodes,worst=rows[:-1],rows[-1]
    total=worst['count']
    print(f"{'Range':>10}"+''.join(f"{'PC'+str(row['node_id']):>11}" for row in nodes)+
          f"{'Last ACK':>11}{'Share':>10}  Distribution")
    for i,label in enumerate(['<=25']+report.LABELS[1:]):
        count=worst['bins'][i]
        pct=100*count/total if total else 0
        share='n/a' if not total else '<0.01%' if count and pct<.01 else (
            '>99.99%' if count<total and pct>=99.995 else f'{pct:.2f}%')
        width=int(pct*.22+.5)
        bar='+' if count and not width else '#'*width
        print(f'{label:>10}'+''.join(f"{r['bins'][i]:>11}" for r in nodes)+
              f'{count:>11}{share:>10}  {bar}')
    print(f"Complete cycles: {total} | Confirmed: {worst['confirmed']} | + marks a small nonzero share")
    print('ACK time includes the return path. The proof uses the timing margin.')

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('file',nargs='?',type=Path,help='PC1 archive or run JSON')
    path=parser.parse_args().file
    if path is None:
        paths=list(Path('results').glob('pc1-*/run_*.json'))
        path=max(paths,key=lambda p:p.stat().st_mtime_ns) if paths else Path('PC1.tar.gz')
    if path.suffix=='.json':
        render(*report.read(path))
        return
    files=verify.read_report(path.parent,1,archive=path)
    names=sorted(p for p in files if p.endswith('.json'))
    if not names:raise ValueError('no PC1 results in this archive')
    for name in names:
        info=json.loads(files[name])
        if not name.endswith('/run_%d.json'%int(info['run_id'])):raise ValueError('run ID mismatch')
        render(*report.validate(info,io.StringIO(files[name[:-5]+'.hist.csv'])))

if __name__=='__main__':
    try:main()
    except (OSError, ValueError, TypeError, IndexError, KeyError, csv.Error, tarfile.TarError, OverflowError, EOFError) as exc:
        sys.exit('Cannot read histogram: '+str(exc)[:160])
