#!/usr/bin/env python3
"""Local protocol integration. Loopback is not physical Ethernet or latency acceptance."""
import csv
import json
import pathlib
import socket
import subprocess
import tempfile
import time
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
BIN = ROOT / 'build/archlab'
sys.path.insert(0,str(ROOT/'tools'))
from compare import summarize


def ports():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as a, socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as b:
        a.bind(('127.0.0.1', 0)); b.bind(('127.0.0.1', 0))
        return a.getsockname()[1], b.getsockname()[1]


def wait_ready(path, proc):
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline and proc.poll() is None:
        if 'READY ' in path.read_text():
            return
        time.sleep(.02)
    raise RuntimeError(f'receiver not ready: {path.read_text()}')


def run_case(peer_ids, active_ids, common=False):
    with tempfile.TemporaryDirectory(prefix='archlab-test-') as tmp:
        root = pathlib.Path(tmp)
        dp, ap = ports()
        group = '239.255.77.77'
        settings = f'interface=lo\nsender_ip=127.0.0.1\ngroup={group}\ndata_port={dp}\nack_port={ap}\nmulticast_loop=true\nwait_mode=poll\nack_timeout_ms=200\nidle_timeout_ms=2000\nstartup_timeout_ms=10000\n'
        if common:
            settings += 'clock_mode=common\nclock_error_ns=5000\n'
        else:
            settings += 'clock_mode=ack\n'
        procs, logs = [], []
        try:
            for node in active_ids:
                path = root / f'pc{node}.conf'
                path.write_text(settings + f'role=receiver\nnode_id={node}\nlocal_ip=127.0.0.{node}\n')
                log = root / f'pc{node}.log'
                with log.open('w') as f:
                    proc = subprocess.Popen([str(BIN), str(path)], stdout=f, stderr=subprocess.STDOUT)
                procs.append(proc); logs.append(log); wait_ready(log, proc)
            path = root / 'pc1.conf'
            expected = ','.join(f'{n}@127.0.0.{n}' for n in peer_ids)
            path.write_text(settings + f'role=sender\nnode_id=1\nlocal_ip=127.0.0.1\nexpected={expected}\nduration_s=1\nwarmup_rounds={10 if len(peer_ids)==len(active_ids) else 0}\noutput_dir={root}/results\n')
            p = subprocess.run([str(BIN), str(path)], text=True, capture_output=True, timeout=15)
            if p.stderr: print('sender stderr:', p.stderr.strip())
            print('\n--- Local loopback test: expected', peer_ids, 'active', active_ids, 'mode', 'common' if common else 'ack', '---')
            print(p.stdout.strip())
            for proc, log in zip(procs, logs):
                proc.wait(timeout=5)
                print(log.read_text().strip())
            meta_files = list((root/'results').glob('*.json'))
            assert len(meta_files)==1, f'no unique metadata: {p.stdout} {p.stderr}'
            m = json.loads(meta_files[0].read_text())
            data = list(csv.DictReader(meta_files[0].with_suffix('.csv').open()))
            assert len(data)==m['cycles_sent']*len(peer_ids), 'CSV is missing per-recipient rows'
            if peer_ids == active_ids:
                assert m['cycles_sent']>0 and m['cycles_sent']==m['cycles_completed'], m
                assert m['duration_completed'] and m['end_confirmed'] and not m['missing_acks'], m
                assert m['result'] in ('PASS_BOUND','NOT_CONFIRMED','FAIL_LATENCY'), m
                assert all(proc.returncode==0 for proc in procs)
                assert all(row['status']=='ACK' and int(row['upper_ns'])>=0 and int(row['done_receiver_raw_ns'])>0 for row in data)
                assert m['protocol_version']==3 and m['receiver_clock']=='CLOCK_MONOTONIC_RAW'
                assert m['transport']=='udp' and m['app_bytes']==m['udp_payload_bytes']==2002
                assert all(int(row['t0_raw_ns']) <= int(row['tx_return_raw_ns']) <= int(row['ack_raw_ns']) and 0<=int(row['rx_app_ns'])<=4294967295 for row in data)
                if common:
                    assert any(row['one_way_ns'] for row in data), 'no valid common timestamps'
                else:
                    assert all(not row['one_way_ns'] for row in data)
                    _, stats = summarize(meta_files[0].with_suffix('.csv'))
                    assert stats['count']==m['cycles_sent']
                    if len(peer_ids)==1: assert stats['ok']==m['confirmed']
                # Check the report generator with real test records.
                subprocess.run(['python3', str(ROOT/'tools/analyze.py'), str(meta_files[0].with_suffix('.csv'))], check=True, stdout=subprocess.DEVNULL)
                assert meta_files[0].with_suffix('.svg').stat().st_size>1000
                subprocess.run(['python3', str(ROOT/'tools/timing_paths.py'), str(meta_files[0].with_suffix('.csv'))], check=True, stdout=subprocess.DEVNULL)
                report = meta_files[0].with_suffix('.paths.txt').read_text()
                assert 'Original result:' in report and 'Conditional cycles <=100 us:' in report
            else:
                assert m['cycles_sent']==1 and m['cycles_completed']==0 and m['missing_acks']>=1, m
                assert m['result']=='FAIL_PROTOCOL_OR_INCOMPLETE' and p.returncode==2, m
        finally:
            for proc in procs:
                if proc.poll() is None:
                    proc.terminate()
                    try: proc.wait(timeout=2)
                    except subprocess.TimeoutExpired: proc.kill(); proc.wait()

if __name__=='__main__':
    run_case([2],[2])
    run_case([2,3],[2,3])
    run_case([2,3],[2,3],common=True)
    run_case([2,3],[2])
    print('\nPASS: local loopback protocol tests (1 and 2 receivers; missing ACK aborts the test).')
