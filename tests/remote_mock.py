"""No SSH connections; test the two script stages with local command stubs."""
from pathlib import Path
import tempfile,subprocess as sp,os,sys
with tempfile.TemporaryDirectory() as td:
    base=Path(td)
    (base/'remote-home').mkdir()
    def script(name,body):
        p=base/name
        p.write_text('#!/bin/bash\nset -eu\n'+body+'\n')
        p.chmod(0o700)
    script('ssh',r'''
cd "$FAKEHOME"
[[ " $* " == *" lab@192.168.77.2 "* ]]
[[ " $* " == *" StrictHostKeyChecking=yes "* ]]
exec bash -c "${!#}"''')
    script('scp',r'''
args=("$@")
src=${args[-2]}
cp -r "$FAKEHOME/${src#*:}" "${args[-1]}"''')
    # Mirror the minimal release without recording anything on the network.
    for f in ['tools','runtime']:
        (base/f).symlink_to(Path(f).resolve())
    env=dict(os.environ,PATH=str(base)+':'+os.environ['PATH'],FAKEHOME=str(base/'remote-home'))
    p=sp.run(['bash',str(base/'tools/remote'),'lab@192.168.77.2','test'],cwd=base,env=env,
             stdout=sp.PIPE,stderr=sp.STDOUT,text=True,timeout=20)
    assert p.returncode==0 and 'SELFTEST OK' in p.stdout,p.stdout
    assert len(list((base/'results').glob('remote-*/results/test-*/*.svg')))==1
    assert not list((base/'remote-home').glob('*/results/remote*'))
    print('PASS: simulated SSH upload, remote self-test, local result copy')
