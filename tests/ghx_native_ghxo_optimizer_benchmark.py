#!/usr/bin/env python3
"""Measure complete optimized search versus independent physical construction."""
import argparse
import hashlib
import itertools
import json
from pathlib import Path
import statistics
import subprocess
import time
from ghx_research_gate import digest,run
from ghx_integrated_ordinal_gate import fixture

def main():
    p=argparse.ArgumentParser()
    p.add_argument("--engine",required=True,type=Path)
    p.add_argument("--out",required=True,type=Path)
    p.add_argument("--notes",type=int,nargs="+",default=[20000,100000])
    p.add_argument("--repeats",type=int,default=3)
    a=p.parse_args()
    if a.repeats<1 or any(n<4097 for n in a.notes):raise ValueError("benchmark bounds")
    root=a.out.resolve();root.mkdir(parents=True)
    binary=a.engine.resolve()/"ghx-embedded-ordinal-research-test"
    editor=a.engine.resolve()/"ghx-edit"
    report={"status":"incomplete","rows":[]}
    def call(*args):
        r=subprocess.run([str(binary),*map(str,args)],text=True,capture_output=True,timeout=1800)
        if r.returncode:raise RuntimeError(r.stderr[-2000:])
        return r.stdout.splitlines()
    def optimized(sources,dest,n):
        rows=call("--optimize-v2",dest,4096,4096,"minimum",n,*sources)
        if len(rows)!=37:raise RuntimeError("benchmark grid")
        candidates=[line.split() for line in rows[:-1]]
        winner=rows[-1].split()
        if winner[0]!="winner" or any(c[0]!="candidate" for c in candidates):raise RuntimeError("report format")
        if winner[1:]!=min(candidates,key=lambda c:int(c[9]))[1:]:raise RuntimeError("winner mismatch")
        if dest.stat().st_size!=int(winner[9]):raise RuntimeError("optimized extent")
        return candidates,winner,digest(dest)
    def independent(sources,folder,n,expected):
        candidates=[];best=None;best_hash=None
        for i,page,g,l in itertools.product(range(len(sources)),(16,64),(256,1024,4096),(256,1024,4096)):
            trial=folder/"trial.ghxo"
            result=call("--embed-v2",sources[i],trial,g,l,n,"minimum",page)[0].split()
            if int(result[0])!=n or int(result[4])!=trial.stat().st_size or result[5]!=expected:
                raise RuntimeError("independent archive identity")
            c=["candidate",str(i),str(page),str(g),str(l),*result[:6],result[7]]
            candidates.append(c)
            if best is None or int(c[9])<int(best[9]):
                best=c;best_hash=digest(trial)
            trial.unlink()
        return candidates,["winner",*best[1:]],best_hash
    try:
        for n in a.notes:
            for case in ("alternating","ternary","mixed"):
                folder=root/f"{case}-{n}";folder.mkdir()
                src=folder/"source.json";_,expected=fixture(src,n,case)
                sources=[]
                for target in (16384,262144):
                    source=folder/f"{target}.ghx"
                    run(editor,"--max-notes",n,src,"import-json",source,"--profile","fast","--block-size",target,"--page-rows",16,"--compact-blocks",timeout=900)
                    sources.append(source)
                source_hashes=[digest(s) for s in sources]
                trials=[]
                for repeat in range(a.repeats):
                    dest=folder/"winner.ghxo"
                    results={};timings={}
                    # Alternate execution order to mitigate systematic warm-cache bias.
                    for method in (("optimized","independent") if repeat%2==0 else ("independent","optimized")):
                        start=time.perf_counter()
                        results[method]=optimized(sources,dest,n) if method=="optimized" else independent(sources,folder,n,expected)
                        timings[method]=time.perf_counter()-start
                    if results["optimized"]!=results["independent"]:raise RuntimeError("physical grid/winner divergence")
                    if [digest(s) for s in sources]!=source_hashes:raise RuntimeError("source changed")
                    winner=results["optimized"][1]
                    if winner[10]!=expected:raise RuntimeError("ordered digest")
                    trials.append(dict(repeat=repeat+1,optimized_seconds=timings["optimized"],independent_seconds=timings["independent"],
                                       speedup=timings["independent"]/timings["optimized"],winner_bytes=int(winner[9]),
                                       bits_per_note=8*int(winner[9])/n,winner_sha256=results["optimized"][2]))
                    dest.unlink()
                row=dict(case=case,notes=n,candidates=36,repeats=trials,
                         median_speedup=statistics.median(t["speedup"] for t in trials),
                         median_optimized_seconds=statistics.median(t["optimized_seconds"] for t in trials),
                         median_independent_seconds=statistics.median(t["independent_seconds"] for t in trials))
                report["rows"].append(row);print(json.dumps(row),flush=True)
                for s in sources:s.unlink()
                src.unlink()
        report["status"]="passed"
    except Exception as exc:
        report["error"]=str(exc);raise
    finally:
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
if __name__=="__main__":main()
