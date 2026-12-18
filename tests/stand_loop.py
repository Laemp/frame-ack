"""Three local processes. Only protocol correctness and memory use are tested."""
from pathlib import Path
from contextlib import ExitStack
import argparse,csv,json,subprocess as sp,tempfile,time
from integration import ports,wait_ready,BIN
import sys,xml.etree.ElementTree as ET
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from tools.report import generate
def run(folder,sec,missing=False):
    folder.mkdir(parents=True,exist_ok=False)
    dp,ap=ports()
    common=f"transport=udp\ninterface=lo\nmulticast_loop=true\nclock_mode=ack\nsender_ip=127.0.0.1\ngroup=239.255.77.77\ndata_port={dp}\nack_port={ap}\nack_timeout_ms=1000\nidle_timeout_ms=6000\nwait_mode=poll\nwarmup_rounds={0 if missing else 100}\nsummary_only=true\n"
    with ExitStack() as stack:
        def launch(k):
            path=folder/f'node{k}.conf'
            tail=(f'role=sender\nexpected=2@127.0.0.2,3@127.0.0.3\noutput_dir={folder}\nduration_s={sec}\n' if k==1 else 'role=receiver\n')
            path.write_text(common+tail+f"node_id={k}\nlocal_ip=127.0.0.{k}\n")
            log=folder/f'node{k}.log'
            with log.open('w') as f:
                proc=sp.Popen([str(BIN),str(path)],stdout=f,stderr=sp.STDOUT)
            def stop():
                if proc.poll() is None:
                    proc.terminate()
                    proc.wait(timeout=4)
            stack.callback(stop)
            if k!=1:wait_ready(log,proc)
            return proc
        rx=[launch(x) for x in ([2] if missing else [2,3])]
        tx=launch(1)
        print(f'Loopback in progress: {folder}, {sec}s, missing={missing}',flush=True)
        end=time.monotonic()+sec+15
        peak=0
        while tx.poll() is None:
            assert time.monotonic()<end
            try:
                for line in Path('/proc',str(tx.pid),'status').read_text().splitlines():
                    if line.startswith('VmHWM:'):peak=max(peak,int(line.split()[1]))
            except OSError:pass
            time.sleep(.2)
        for p in rx:p.wait(timeout=8)
        print('Sender peak resident KiB (sampled)',peak)
        for i in sorted(folder.glob('*.log')):print(i.read_text())
        path,=folder.glob('*.json')
        obj=json.loads(path.read_text())
        with path.with_suffix('.hist.csv').open() as f: rows=list(csv.DictReader(f))
        assert obj['multicast_loop'] and obj['summary_only'] and obj['site']=='unspecified'
        assert [int(r['node_id']) for r in rows]==[2,3,0]
        for r in rows:
            assert int(r['run_id'])==obj['run_id']
            assert sum(int(v) for v in list(r.values())[7:])==int(r['count'])
        if missing:
            assert obj['result']=='FAIL_PROTOCOL_OR_INCOMPLETE' and obj['cycles_sent']==1 and tx.returncode==2
            assert obj['missing_acks']==1 and obj['cycles_completed']==0 and int(rows[-1]['count'])==0
        else:
            n=obj['cycles_completed']
            assert n>0 and n==obj['cycles_sent'] and 2*n==obj['ack_count']
            assert obj['end_acks']==2 and obj['duration_completed'] and obj['end_confirmed']
            assert obj['elapsed_ns']>=sec*10**9 and all(int(r['count'])==n for r in rows)
            assert obj['confirmed']==sum(int(r['confirmed']) for r in rows[:2])
            assert int(rows[2]['peak_ns'])==obj['max_upper_ns']
            assert all(p.returncode==0 for p in rx) and tx.returncode in (0,3)
            assert (int(rows[2]['confirmed'])==n)==(obj['result']=='PASS_BOUND')
        assert 'loopback' in generate(path)
        ET.parse(path.with_suffix('.svg'))
        print('PASS: local 3-role loopback checks.',flush=True)
if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--seconds',type=int,default=1)
    p.add_argument('--out',type=Path)
    args=p.parse_args()
    with tempfile.TemporaryDirectory() as td:
        root=(args.out or Path(td)).resolve()
        run(root/'full',args.seconds)
        run(root/'missing',1,True)
