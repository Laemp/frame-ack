#!/usr/bin/env python3
"""Verify causal bounds against synthetic known events and all-anchor brute force."""
import math
from pathlib import Path
import random
import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from timing_paths import Samples, conditional_bounds, ceil_div, SCALE, counts


def example(forward, reverse, rate_ppm=0, offset=67381133124567):
    data = Samples()
    start = 123817070000000
    truth = []
    for f,r in zip(forward,reverse):
        actual = start+f
        b = offset+(actual*SCALE)//(SCALE+rate_ppm)
        data.append(start,actual+r,b)
        truth.append(f)
        start = actual+r+20
    return data,truth


def brute(data,ppm,margin):
    lo=[];hi=[]
    for i,(si,bi) in enumerate(zip(data.send,data.done)):
        lows=[];highs=[]
        for sj,rj,bj in zip(data.send,data.ack,data.done):
            d=bi-bj
            lows.append((sj-si+d)*SCALE-abs(d)*ppm)
            highs.append((rj-si+d)*SCALE+abs(d)*ppm)
        lo.append(max(0,max(lows)//SCALE-margin))
        hi.append(ceil_div(min(highs),SCALE)+margin)
    return lo,hi


if __name__=='__main__':
    f=[50000]*40
    r=[30000]*40
    r[8]=250000
    f[25]=220000
    data,truth=example(f,r)
    lo,hi=conditional_bounds(data,10000,2000)
    assert all(l<=t<=h for l,t,h in zip(lo,truth,hi))
    assert hi[8] <= 100000, (lo[8],hi[8]) # large return-only spike
    assert lo[25] > 100000, (lo[25],hi[25]) # large forward spike
    assert (list(lo),list(hi))==brute(data,10000,2000)
    rng=random.Random(4129)
    for i in range(100):
        ppm=rng.randint(-8000,8000)
        f=[rng.randint(35000,220000) for _ in range(100)]
        r=[rng.randint(10000,150000) for _ in f]
        data,truth=example(f,r,rate_ppm=ppm,offset=rng.randrange(0,10**14))
        lo,hi=conditional_bounds(data,10000,2000)
        assert all(l<=t<=h for l,t,h in zip(lo,truth,hi))
        assert (list(lo),list(hi))==brute(data,10000,2000)
        for j in range(len(f)):
            assert hi[j] <= data.ack[j]-data.send[j]+2000
    bad,_=example([50000]*30,[30000]*30,rate_ppm=10000)
    try:
        conditional_bounds(bad,0,0)
    except ValueError:
        pass
    else:
        # 30 samples at 1% drift may remain compatible with the loose causal
        # intervals. Stretch the run until the rate assumption is inconsistent.
        bad,_=example([50000]*300,[30000]*300,rate_ppm=10000)
        try: conditional_bounds(bad,0,0)
        except ValueError: pass
        else: raise AssertionError('inconsistent clock model accepted')
    print('PASS: O(n) causal bounds == all-anchor intersections; known forward/return spikes; clock-rate mismatch detection')
