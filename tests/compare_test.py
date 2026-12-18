#!/usr/bin/env python3
"""Deterministic offline fixtures. They are neither measurements nor acceptance."""
import csv
import contextlib
import io
import json
from pathlib import Path
import sys
import tempfile
sys.path.insert(0, str(Path(__file__).resolve().parents[1]/'tools'))
from compare import summarize, compare

def expect_rejection(call):
    try:
        call()
    except ValueError:
        return
    raise AssertionError("bad comparison accepted")

def test():
    fixture=[('udp',-1),('udp',2),('l2',2),('l2-bypass',2)]
    with tempfile.TemporaryDirectory() as tmp:
        root=Path(tmp)
        log=root/'samples.log'
        lines=[]
        for i,(mode,cpu) in enumerate(fixture+fixture[::-1],1):
            m=dict(run_id=i,protocol_version=3,transport=mode,clock_mode='ack',
                   local_ip='192.168.77.1',expected_peers=[{'id':2},{'id':3}],multicast_loop=False,
                   frame_bytes=2048,ack_frame_bytes=118,app_bytes=2002,limit_ns=100000,
                   local_margin_ns=1000,duration_completed=True,end_confirmed=True,
                   result='NOT_CONFIRMED',group='239.255.77.77',wait_mode='spin',warmup_completed=0,
                   duration_s=1,cycles_sent=2,cycles_completed=2,ack_count=4,confirmed=3,unconfirmed=1,
                   max_upper_ns=101000,receiver_duplicates=0,receiver_errors=0,missing_acks=0,
                   duplicate_acks=0,invalid_acks=0,foreign_or_stale_acks=0)
            path=root/f'run_{i}.csv'
            path.with_suffix('.json').write_text(json.dumps(m))
            with path.open('w') as f:
                w=csv.writer(f)
                w.writerow('run_id seq node_id t0_raw_ns ack_raw_ns upper_ns tx_return_raw_ns rx_app_ns status timing_proof done_receiver_raw_ns processed'.split())
                for seq,start,u2,u3 in [(1,10,99000,92000),(2,100010,101000,90000)]:
                    for node,u in [(2,u2),(3,u3)]:
                        w.writerow((i,seq,node,start,start+u,u,start+2000,100*node,'ACK',
                                    'CONFIRMED' if u<=99000 else 'UNCONFIRMED',start+40000,seq))
            _,s=summarize(path)
            assert s['count']==2 and s['ok']==1 and s['p50']==100 and s['maximum']==101
            assert s['gap99']==1 and s['app99']==.3 and s['tx99']==2 and s['worst']==2
            lines.append(f'SAMPLE {cpu} results/{path.name}')
        with contextlib.redirect_stdout(io.StringIO()):
            log.write_text('\n'.join(lines[:2]))
            assert not compare(log)
            log.write_text('\n'.join(lines+['SUITE COMPLETE']))
            assert compare(log)
            log.write_text('\n'.join(lines[:-1]+[lines[0],'SUITE COMPLETE']))
            expect_rejection(lambda: compare(log))
            old=path.read_text()
            path.write_text(old.replace(',101000,',',100000,'))
            expect_rejection(lambda: summarize(path))
        print('PASS: synthetic suite analysis, worst receiver per cycle, margins, missing steps, duplicate trials and data corruption')
if __name__=='__main__': test()
