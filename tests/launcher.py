"""Exercise a copy of the launcher against dummy sysfs and command shims.
No real privileged commands, hardware or network. All checks use a private test folder.
"""
from pathlib import Path
import os, subprocess, tempfile, unittest, shutil
ROOT=Path(__file__).resolve().parents[1]
def put(file,text):
    file.write_text('#!/bin/bash\nset -eu\n'+text+'\n')
    file.chmod(0o700)
class TestKit(unittest.TestCase):
    def setUp(self):
        case=tempfile.TemporaryDirectory()
        self.addCleanup(case.cleanup)
        self.t=d=Path(case.name)
        (d/'build').mkdir()
        (d/'build/local').symlink_to(ROOT/'build/archlab')
        (d/'libexec').symlink_to(ROOT/'runtime/libexec')
        (d/'tools-mock').mkdir()
        path=d/'tools-mock'
        put(path/'sudo','[[ $1 == -- && $2 == "$PWD"/tools-mock/* ]]; shift; exec "$@"')
        put(path/'su','[[ $4 == "exec $PWD/tools-mock/"* ]]; exec bash -c "$4"')
        put(path/'setpriv',r'''
if [[ $1 == --help ]]; then echo --ambient-caps; exit 0; fi
[[ "$*" == *"--ambient-caps=-all,+net_raw --no-new-privs"* ]] || exit 40
echo "mock: $*" >> events
if [[ -e broken ]]; then exit 2; fi
if [[ -e change ]]; then echo 30 > net/enx/ifindex; fi
if [[ -e failtime ]]; then exit 3; fi
exit 0''')
        put(path/'ip',r'''
if [[ $1 == -o && $4 == show ]]; then
  if [[ -e routed && $8 == enx && $2 == -4 ]]; then echo "default via 192.0.2.1 dev enx"; fi
  if [[ -e routed6 && $8 == enx && $2 == -6 ]]; then echo "default via fe80::1 dev enx"; fi
  exit 0
fi
[[ $1 == link && $2 == set && $3 == dev ]] || exit 66
echo "ip $*" >> events
case $5 in
  up) echo 0x1003 > "net/$4/flags"; echo 1 > "net/$4/carrier";;
  down) echo 0x1002 > "net/$4/flags"; echo 0 > "net/$4/carrier";;
  mtu) if [[ -e reject ]]; then exit 2; fi; echo "$6" > "net/$4/mtu";;
  *) exit 77;;
esac''')
        put(path/'ethtool',r"""
case $1 in
-i) echo 'driver: r8152'; echo 'firmware-version: rtl8153b-2 v2';;
-c) echo "rx-usecs: $(cat rx)";;
-C) echo "ethtool $*" >> events; echo "$4" > rx;;
--show-eee) echo 'EEE status: disabled';;
*) exit 1;;
esac""")
        (d/'rx').write_text('15000')
        self.dev('enx')
        self.dev('wlan0')
        (d/'net/wlan0/wireless').mkdir()
        (d/'events').touch()
        s=(ROOT/'runtime/lab').read_text().replace('net=/sys/class/net','net=$PWD/net').replace(
                'PATH=/usr/sbin','PATH="$PWD/tools-mock":/usr/sbin')
        # Only invoke mocks. A missing shim must never fall through to a real privileged command.
        s=s.replace('admin() {','admin() {\n    [[ $1 == "$PWD"/tools-mock/* ]] || exit 88')
        s=s.replace('sudo -- "$@"','"$PWD/tools-mock/sudo" -- "$@"').replace('su --shell','"$PWD/tools-mock/su" --shell')
        s=s.replace('n<50','n<2').replace('sleep .3','sleep .01')
        (d/'lab').write_text(s)
    def dev(self,name):
        path=self.t/'net'/name
        (path/'device').mkdir(parents=True)
        for k,v in dict(address='02:00:00:00:00:01',carrier=1,speed=1000,duplex='full',mtu=1500,
                        flags='0x1003',ifindex=3,type=1).items():
            (path/k).write_text(str(v)+'\n')
    def runlab(self,*args,rc=0):
        p=subprocess.run(['bash','lab',*args],cwd=self.t,text=True,capture_output=True,timeout=10)
        self.assertEqual(p.returncode,rc,p.stdout+p.stderr)
        return p.stdout
    def events(self):return (self.t/'events').read_text()
    def test_nic_detection_and_argv(self):
        self.assertNotIn('wlan',self.runlab('check'))
        self.assertEqual(self.events(),'')
        for args in [('1','--seconds','-1'),('1','--seconds','601.0'),('2','--seconds','600'),('2','--two'),('3','--channel','255'),
                     ('1','--dev','../lo'),('2','--dev','wlan0'),('1','--dev','enx;id')]:
            self.runlab(*args,rc=1)
        self.assertEqual(self.events(),'')
    def test_extended(self):
        for sec in ('0','601','3600','86400','4294967297'):
            self.runlab('1','--seconds',sec)
            cfg=max((self.t/'results').glob('*/pc1.conf'),key=lambda p:p.stat().st_mtime_ns)
            self.assertIn('duration_s='+sec+'\n',cfg.read_text())
            self.assertIn('summary_only=true',cfg.read_text())
        self.runlab('1','--compare','--seconds','1800')
        self.assertIn('--compare --seconds 1800',self.events())
    def test_ten_minutes(self):
        self.runlab('1','--seconds','600')
        cfg,=(self.t/'results').glob('*/pc1.conf')
        self.assertIn("duration_s=600\n",cfg.read_text())
        self.assertEqual(self.events().count('dev enx mtu 1500'),1)
    def test_config_restore(self):
        for args,dur,n,rc in [(('1','--two'),10,1,0),(('1','--seconds','20','--su'),20,2,0),(('1',),300,2,3)]:
            if rc==3:(self.t/'failtime').touch()
            self.runlab(*args,rc=rc)
            conf=max((self.t/'results').glob('*/pc1.conf'),key=lambda x:x.stat().st_mtime_ns)
            fields=dict(i.split('=',1) for i in conf.read_text().splitlines())
            self.assertEqual(fields['duration_s'],str(dur))
            self.assertEqual(fields['auto_pair'],'true')
            self.assertEqual(fields['interface'],'enx')
            self.assertEqual(len(fields['expected'].split(',')),n)
            self.assertEqual((self.t/'net/enx/mtu').read_text().strip(),'1500')
        self.assertEqual(self.events().count('dev enx mtu 2048'),3)
        self.assertEqual(self.events().count('dev enx mtu 1500'),3)
    def test_formats(self):
        for args in [('1','--compare','--compact'),('3','--compact'),('1','--compare','--seconds','0')]:
            self.runlab(*args,rc=1)
        self.assertEqual(self.events(),'')
        self.runlab('1','--compact','--two')
        cfg,=(self.t/'results').glob('*/pc1.conf')
        self.assertIn("compact_ack=true",cfg.read_text())
        self.runlab('1','--two','--compare','--seconds','3')
        self.runlab('2','--compare')
        self.assertIn('--compare --seconds 3',self.events())
        self.assertIn('--compare --seconds 10',self.events())
    def test_rx_option(self):
        (self.t/'net/enx/mtu').write_text('3000\n')
        (self.t/'net/enx/speed').write_text('1000\n')
        self.runlab('2','--rx128',rc=1)
        self.assertNotIn('ethtool -C',self.events())
        (self.t/'net/enx/device').rmdir()
        real=self.t/'adapter/interface'
        real.mkdir(parents=True)
        (real.parent/'speed').write_text('5000\n')
        (self.t/'net/enx/device').symlink_to(real)
        self.runlab('2','--rx128','--compare')
        self.assertIn('ethtool -C enx rx-usecs 128', self.events())
        self.assertTrue(self.events().strip().endswith('ethtool -C enx rx-usecs 15000'))
        (self.t/'broken').touch()
        self.runlab('2','--rx128',rc=2)
        self.assertEqual(self.events().count('ethtool -C enx rx-usecs 15000'),2)
        self.assertEqual((self.t/'rx').read_text().strip(),'15000')
    def test_avoid_default(self):
        for file in ('routed','routed6'):
            (self.t/file).touch()
            self.runlab('1','--dev','enx',rc=1)
            (self.t/file).unlink()
        self.dev('enp2')
        self.runlab('1',rc=1)
        self.assertEqual(self.events(),'')
        (self.t/'net/enp2/mtu').write_text('3000\n')
        self.runlab('3','--dev','enp2')
        self.assertNotIn('ip link',self.events())
    def test_restore_on_error(self):
        (self.t/'net/enx/flags').write_text('0x1002\n')
        (self.t/'net/enx/carrier').write_text('0\n')
        (self.t/'broken').touch()
        self.runlab('2',rc=2)
        self.assertTrue(self.events().strip().endswith('dev enx down'))
        self.assertEqual((self.t/'net/enx/mtu').read_text().strip(),'1500')
    def test_ifindex_change(self):
        (self.t/'change').touch()
        self.runlab('2',rc=4)
        self.assertNotIn('dev enx mtu 1500',self.events())
    def test_mtu_failure(self):
        (self.t/'reject').touch()
        self.runlab('1',rc=1)
        self.assertNotIn('mock:',self.events())
    def test_offline_probe_and_no_configuration(self):
        self.assertIn("CHECK OK",self.runlab("check","--dev","enx"))
        self.assertEqual(self.events(),"")
        self.runlab("probe","--dev","enx")
        self.assertIn("--probe-port enx",self.events())
        self.assertEqual((self.t/"net/enx/mtu").read_text().strip(),"1500")
        probe,=(self.t/"results").glob("probe-*")
        self.assertFalse(list(probe.glob("*.conf")))
        self.assertTrue((probe/"after.txt").is_file())
        self.assertFalse(list(probe.glob("*.json")))
        self.runlab("probe","--two",rc=1)
    def test_check_bad_speed_and_permissions(self):
        (self.t/"net/enx/speed").write_text("100\n")
        self.runlab("check",rc=1)
        (self.t/"net/enx/speed").write_text("1000\n")
        self.runlab("check","--cpu","9999",rc=1)
        (self.t/"net/enx/carrier").write_text("0\n")
        self.runlab("check",rc=1)
        (self.t/"net/enx/carrier").write_text("1\n")
        self.runlab("probe","--prepared",rc=1)
        self.runlab("2","--prepared","--su",rc=1)
        self.assertEqual(self.events(),"")
        put(self.t/'tools-mock/setpriv','exit 1')
        self.runlab("check",rc=1)
        (self.t/"net/enx/mtu").write_text("2048\n")
        self.assertIn("CHECK OK",self.runlab("check","--prepared"))
        self.assertEqual(self.events(),"")
    def test_prepared_mode_uses_no_admin_and_never_touches_a_port(self):
        (self.t/"net/enx/mtu").write_text("3000\n")
        # A stub executable, never a real Ethernet operation.
        (self.t/"build/local").unlink()
        put(self.t/"build/local",'echo "$*" >> prepared_calls')
        self.runlab("probe","--prepared")
        self.runlab("3","--prepared")
        self.assertEqual(self.events(),"")
        self.assertIn("--probe-port enx",(self.t/"prepared_calls").read_text())
        self.assertIn("pc3.conf --cpu",(self.t/"prepared_calls").read_text())
        self.assertEqual((self.t/"net/enx/mtu").read_text().strip(),"3000")
    def test_export_whitelist_cleanup_and_redaction(self):
        import tarfile
        self.runlab("probe")
        self.runlab("2")
        self.runlab("1")
        path,=(self.t/"results").glob("pc1-*")
        (path/"pc1.log").write_text("PC1 start | 00:11:22:33:44:55\nRESULT NOT_CONFIRMED reason=ok\n[sudo] password for nobody:\n")
        (path/"run_444.json").write_text('{"interface":"enx001122334455"}\n')
        (path/"run_444.hist.csv").write_text("run_id\n444\n")
        (path/"unrelated").write_text("private-text-token")
        (path/"run_555.json").symlink_to("unrelated")
        (path/"pc2.log").write_text("private-text-token")
        self.runlab("save","1")
        with tarfile.open(self.t/"PC1.tar.gz") as ar:
            names="\n".join(ar.getnames())
            contents="\n".join(ar.extractfile(m).read().decode() for m in ar if m.isfile())
            for part in ('/index.txt','/host.txt','/before.txt','/after.txt','/status.txt','/pc1.conf','/run_444.json','/run_444.hist.csv','/probe.log'):
                self.assertIn(part,names)
            self.assertNotIn("pc2-",names)
            self.assertNotIn("555", "".join(i for i in ar.getnames() if i.endswith("/run_555.json")))
            for private in ("00:11:22:33:44:55","02:00:00:00:00:01","private-text-token","enx001122334455","password for nobody"):
                self.assertNotIn(private,contents)
            self.assertIn("RESULT NOT_CONFIRMED",contents)
            self.assertIn("[MAC]",contents)
            self.assertNotIn("\\n[pc1-",contents)
        self.assertTrue((self.t/"PC2.tar.gz").is_file())
    def test_report_on_early_failure_and_without_binary(self):
        import tarfile
        (self.t/'routed').touch()
        self.runlab('3',rc=1)
        with tarfile.open(self.t/"PC3.tar.gz") as ar:
            text=ar.extractfile("PC3/index.txt").read().decode()
            self.assertIn("final_stage=ports",text)
            self.assertIn("exit_code=1",text)
        self.assertEqual(self.events(),"")
        (self.t/'build/local').unlink()
        self.assertIn("REPORT READY",self.runlab('save','3'))
        self.runlab('save','4',rc=1)
        self.runlab('save','1','--dev','../lo',rc=1)
    def test_unexpected_cleanup_failure(self):
        (self.t/'change').touch()
        self.runlab("3",rc=4)
        status,=(self.t/'results').glob('pc3-*/status.txt')
        self.assertIn("restoration_failed=1",status.read_text())
        self.assertIn("exit_code=4",status.read_text())
        self.assertTrue((self.t/'PC3.tar.gz').is_file())


if __name__=='__main__':unittest.main()
