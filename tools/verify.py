#!/usr/bin/env python3
"""Match PC1/2/3 reports without unpacking archives. No network access."""
import argparse
import csv
import io
import json
from pathlib import Path
import re
import sys
import tarfile

SUMMARY = re.compile(r"^RECEIVER node=([23]) run=(\d+) warmup=(\d+) data_processed=(\d+) duplicates=(\d+) errors=(\d+) end=(yes|no)$",re.M)

def read_report(folder, pc, archive=None):
    label = "PC%d" % pc
    allowed = re.compile(label + r"/pc" + str(pc) + r"-[0-9]{8}-[0-9]{6}-[A-Za-z0-9]{6}/(?:status\.txt|pc[123]\.log|run_[0-9]+\.(?:json|hist\.csv))$")
    data = {}
    length = 0
    with tarfile.open(archive or folder/(label+".tar.gz"), "r:gz") as ar:
        for m in ar:
            if not m.isfile() or not allowed.fullmatch(m.name):
                continue
            if m.name in data or m.size > 2097152:
                raise ValueError(label+" contains a duplicate or oversized file")
            length += m.size
            if length > 33554432:
                raise ValueError(label+" exceeds the analysis limit")
            data[m.name] = ar.extractfile(m).read().decode("utf-8",errors="replace")
    return data

def check(cond, message):
    if not cond:
        raise ValueError(message)

def check_run(allfiles, name, meta):
    r = int(meta["run_id"])
    n = int(meta["cycles_sent"])
    ok = meta["result"]
    check(r>0 and name.endswith("/run_%s.json"%r), "invalid run ID")
    check([p["id"] for p in meta["expected_peers"]]==[2,3], "requires PC2 and PC3")
    check(meta["auto_pair"] and not meta["multicast_loop"] and meta["site"]=="campus"
          and meta["transport"]=="l2" and meta["frame_bytes"]==2048 and meta["clock_mode"]=="ack"
          and meta["limit_ns"]==100000 and meta["local_margin_ns"]==1000, "unexpected test settings")
    check(ok in ("PASS_BOUND","NOT_CONFIRMED") and meta["reason"]=="ok","incomplete exchange")
    seconds=meta["duration_s"]
    check(type(seconds) is int and 0<=seconds<2**64,"invalid test duration")
    manual=meta.get("manual_stop",False)
    check(type(manual) is bool and manual==(seconds==0) and meta["elapsed_ns"]>0 and
          (not manual or not meta["comparison_step"]), "inconsistent duration or stop mode")
    check(meta["duration_completed"] and meta["elapsed_ns"]>=meta["duration_s"]*1000000000
          and meta["warmup_sent"]==meta["warmup_completed"]==100, "incomplete warmup or duration")
    check(n>0 and n==meta["cycles_completed"] and meta["ack_count"]==2*n and meta["end_acks"]==2
          and meta["end_confirmed"], "unexpected counts or missing END")
    check(all(meta[k]==0 for k in ("missing_acks","duplicate_acks","foreign_or_stale_acks",
          "invalid_acks","receiver_duplicates","receiver_errors","definite_violations")), "errors or missing replies")
    rows=list(csv.DictReader(io.StringIO(allfiles[1][name[:-5]+".hist.csv"])))
    check([row["node_id"] for row in rows]==["2","3","0"],"unexpected histogram")
    for row in rows:
        check(int(row["run_id"])==r and int(row["count"])==n and 0<=int(row["confirmed"])<=n
              and sum(int(v) for k,v in row.items() if k.startswith(("b","above")))==n,
              "histogram and sender counts disagree")
    proven=int(rows[-1]["confirmed"])
    check(int(rows[-1]["peak_ns"])==meta["max_upper_ns"] and
          meta["confirmed"]==sum(int(row["confirmed"]) for row in rows[:2]) and
          meta["confirmed"]+meta["unconfirmed"]==2*n, "ACK statistics disagree")
    check((ok=="PASS_BOUND")== (proven==n) == (meta["max_upper_ns"]+meta["local_margin_ns"]<=100000),
          "timing verdict disagrees with histogram")
    for pc in (2,3):
        found=[]
        for path, text in allfiles[pc].items():
            if path.endswith("/pc%d.log"%pc):
                found.extend(m for m in SUMMARY.findall(text) if int(m[1])==r)
        check(len(found)==1,"PC%d has no unique matching completion record"%pc)
        check(found[0]==(str(pc),str(r),"100",str(n),"0","0","yes"),"PC%d counters disagree"%pc)
    return n,proven

def verify(folder):
    files={i:read_report(folder,i) for i in (1,2,3)}
    for i in (1,2,3):
        issues=sum(1 for k,v in files[i].items() if k.endswith("/status.txt") and
                   re.search(r'^restoration_failed=1$',v,re.M))
        if issues:
            print("WARNING | PC%d | check port restoration in %d attempt(s)"%(i,issues))
    runs=[name for name in files[1] if name.endswith(".json")]
    if not runs:
        print("No physical PC1 result found. Review the index.txt files for startup failures.")
        return 2
    overall=0
    for name in sorted(runs):
        try:
            m=json.loads(files[1][name])
            if len(m["expected_peers"])==1:
                print("SKIP | %s | two-PC trial"%Path(name).stem)
                continue
            n,proven=check_run(files,name,m)
            seconds=m["duration_s"]
            kind=f"manual ({m['elapsed_ns']/1e9:.3f} s)" if not seconds else f"{seconds} s" + (" comparison" if m["comparison_step"] else
                                  " extended" if seconds>300 else " diagnostic" if seconds<300 else "")
            print("MATCH | run %s | %s | PC1=PC2=PC3 %s cycles | confirmed %s/%s | %s"%
                  (m["run_id"],kind,n,proven,n,m["result"]))
            overall+=1
        except (ValueError,TypeError,KeyError,IndexError,AttributeError,csv.Error) as e:
            print("CHECK | %s | %s"%(Path(name).stem,str(e)[:140]))
    print("Matched three-role trials: %d. This checks consistency only. Verify each verdict and the physical setup."%overall)
    return 0 if overall else 2

if __name__=="__main__":
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument("folder",nargs="?",type=Path,default=Path("."),help="directory with all three PC archives")
    args=ap.parse_args()
    try:
        sys.exit(verify(args.folder))
    except (OSError,ValueError,tarfile.TarError,EOFError) as exc:
        print("Cannot read all three reports. %s"%exc,file=sys.stderr)
        sys.exit(2)
