from pathlib import Path
import subprocess as sp, shutil, tempfile, sys, os, time, tarfile, random, json
import argparse,signal
parser=argparse.ArgumentParser(description="Run the three launchers on a test-only loopback transport")
parser.add_argument("--seconds",type=int,default=1,help="Single trial duration, positive seconds. Use 300 to test the default.")
seconds=parser.parse_args().seconds
if seconds<1:parser.error("--seconds must be positive")
root = Path.cwd()
exe = (root/'build/test-only-local').resolve()
with tempfile.TemporaryDirectory(prefix='arch lab ') as d:
    base=Path(d)
    env = dict(os.environ, TESTPORT=str(random.randrange(28000,47000)))
    for i in [1,2,3]:
        p=base/str(i)
        (p/'build').mkdir(parents=True)
        (p/'mock-tools').mkdir()
        (p/'build/local').symlink_to(exe)
        (p/'mock-tools/ip').write_text('#!/bin/bash\n[[ $1 == -o ]] || exit 43\nexit 0\n')
        (p/'mock-tools/ip').chmod(0o700)
        path=p/'net/lo'
        (path/'device').mkdir(parents=True)
        for key,value in dict(address='02:00:00:00:00:0'+str(i),carrier=1,speed=1000,duplex='full',mtu=3000,flags='0x1003',ifindex=1,type=1).items():
            (path/key).write_text(str(value)+'\n')
        s=(root/'runtime/lab').read_text().replace('net=/sys/class/net','net=$PWD/net').replace('PATH=/usr/sbin','PATH="$PWD/mock-tools":/usr/sbin')
        s=s.replace('admin() {','admin() {\n    exit 81')
        (p/'lab').write_text(s)
        shutil.copytree(root/'runtime/libexec',p/'libexec')
        shutil.copytree(root/'tools',p/'tools')
        c=p/'libexec/collect.sh'
        c.write_text(c.read_text().replace('net=/sys/class/net','net=$PWD/net'))
    def attempt(compare,manual=False):
        processes=[]
        try:
            for i in (2,3,1):
                p=base/str(i)
                args=['bash','lab',str(i),'--prepared']
                if compare:args+=['--compare']
                if i==1 and manual:args+=['--seconds','0','--compact']
                elif i==1 and (compare or seconds!=300):args+=['--seconds','1' if compare else str(seconds)]
                proc=sp.Popen(args,cwd=p,env=env,text=True,start_new_session=True,stdout=sp.PIPE,stderr=sp.STDOUT)
                processes.append((i,proc))
            if manual:
                # Mirror a terminal Ctrl+C directed to the PC1 process group.
                limit=time.monotonic()+12
                while not any("Ctrl+C once" in x.read_text() for x in (base/'1'/'results').glob('pc1-*/pc1.log')):
                    assert time.monotonic()<limit and proc.poll() is None,"manual sender did not start"
                    time.sleep(.03)
                time.sleep(.35)
                os.killpg(proc.pid,signal.SIGINT)
            for i,proc in processes:
                output=proc.communicate(timeout=40 if compare else 40+seconds)[0]
                assert proc.returncode in ([0,3] if i==1 and not compare else [0]),output
                p=base/str(i)
                archive=p/f"PC{i}.tar.gz"
                assert 'REPORT READY' in output,output
                if i==1:
                    assert output.count('ACK histogram (us)')==(4 if compare else 1),output
                    if manual:assert 'MANUAL RUN' in output and 'missing_ack=0 end_ack=2' in output,output
                shutil.copy2(archive,base)
                with tarfile.open(archive) as tar:
                    index=tar.extractfile(f'PC{i}/index.txt').read().decode()
                    assert ('RECEIVER' if i!=1 else 'RESULT') in index,index
                    for f in tar:
                        if f.isfile():
                            contents=tar.extractfile(f).read()
                            assert b'02:00:00:00:00:' not in contents
                            assert b'\x00' not in contents
                            if f.name.endswith('.json'):json.loads(contents)
            v=sp.run(['bash','lab','verify',d],cwd=root,capture_output=True,text=True)
            print(v.stdout,flush=True)
            replay=sp.run(['bash','lab','hist',str(base/'PC1.tar.gz')],cwd=root,capture_output=True,text=True)
            assert replay.returncode==0 and replay.stdout.count('ACK histogram (us)')==v.stdout.count("MATCH |"),replay
            latest=sp.run(['bash','lab','hist'],cwd=base/'1',capture_output=True,text=True)
            assert latest.returncode==0 and latest.stdout.count('Last ACK')==1,latest
            assert latest.stdout.strip() in replay.stdout,latest
            if manual:
                assert '| manual (' in v.stdout,v
            elif not compare:
                assert f"| {seconds} s" in v.stdout,v
                if seconds>300:assert f"| {seconds} s extended" in v.stdout,v
            assert v.returncode==0 and v.stdout.count("MATCH |")== (6 if manual else 5 if compare else 1),v
        finally:
            for i,p in processes:
                if p.poll() is None: p.kill(); p.wait()
    attempt(False)
    attempt(True)
    attempt(False,manual=True)
    (base/'PC3.tar.gz').unlink()
    assert sp.run(['bash','lab','verify',d],capture_output=True).returncode==2
    for f in (base/'3'/'results').glob('pc3-*/pc3.log'):
        f.write_text(f.read_text().replace('end=yes','end=no'))
    sp.run(['bash','lab','save','3'],cwd=base/'3',check=True)
    shutil.copy2(base/'3'/'PC3.tar.gz',base)
    v=sp.run(['bash','lab','verify',d],capture_output=True,text=True)
    assert v.returncode==2 and v.stdout.count("PC3 counters disagree")==6,v
    print('PASS: three launchers, real codecs over a test-only localhost transport, reports and mismatched counts')
