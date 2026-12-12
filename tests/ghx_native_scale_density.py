#!/usr/bin/env python3
"""Measure complete GHXO size on explicit synthetic record streams.

Input records are written individually; the fixture recipe is never used by
the encoder or reader. Report native full-digest validation separately from
sampled ordinal validation. No external compressor or count shortcut.
"""
import argparse
import hashlib
import json
from pathlib import Path
import random
import struct
import subprocess
import time
from ghx_research_gate import digest,run

def main():
    p=argparse.ArgumentParser()
    p.add_argument("--engine",required=True,type=Path)
    p.add_argument("--out",required=True,type=Path)
    p.add_argument("--notes",type=int,choices=(1000000,10000000,100000000),default=1000000)
    p.add_argument("--case",choices=("alternating","ternary","mixed"),required=True)
    a=p.parse_args()
    root=a.out.resolve();root.mkdir(parents=True)
    editor=a.engine.resolve()/"ghx-edit";binary=a.engine.resolve()/"ghx-embedded-ordinal-research-test"
    report=dict(status="incomplete",case=a.case,notes=a.notes,rows=[])
    n=a.notes
    def call(*args,query=""):
        r=subprocess.run([str(binary),*map(str,args)],input=query,text=True,capture_output=True,timeout=18000)
        if r.returncode:raise RuntimeError(r.stderr[-2000:])
        return r.stdout.splitlines()
    def note(i):
        if a.case=="alternating":s=i%2
        elif a.case=="ternary":s=i%3
        else:
            # Deterministic heterogeneous fixture, not a random entropy bound.
            s=i%2 if (i//65536)%2==0 else 2+((i*2654435761 ^ (i>>5))%1024)
        return b"[%d,1,0]"%s
    try:
        src=root/"source.json";h=hashlib.sha256();raw_bytes=0
        with src.open("wb") as out:
            out.write(b'{"song":{"notes":[{"sectionNotes":[')
            for i in range(n):
                b=note(i)
                if i:out.write(b",")
                out.write(b);record=struct.pack("<II",0,len(b))+b
                h.update(record);raw_bytes+=len(record)
            out.write(b"]}]}}")
        expected=h.hexdigest()
        report.update(record_sha256=expected,source_json_bytes=src.stat().st_size,raw_record_bytes=raw_bytes)
        rng=random.Random(92173)
        ordinals=sorted(set([0,n-1,255,256,1023,1024,4095,4096]+[rng.randrange(n) for _ in range(128)]))
        # One extra strict coverage candidate on the largest fast seed.
        # All rows are individually generated; require indexed coverage
        # rather than trusting the force option to imply eligibility.
        for profile in ("fast","absolute"):
            for block_size in (262144,8388608):
                source=root/"source.ghx";dest=root/"trial.ghxo"
                start=time.perf_counter()
                run(editor,"--max-notes",n,src,"import-json",source,"--profile",profile,
                    "--block-size",block_size,"--page-rows",16,"--compact-blocks",timeout=18000)
                import_seconds=time.perf_counter()-start;before=digest(source)
                policies=("minimum","force") if profile=="fast" and block_size==8388608 else ("minimum",)
                for policy in policies:
                    start=time.perf_counter()
                    fields=call("--embed-v2",source,dest,4096,4096,n,policy)[0].split()
                    build_seconds=time.perf_counter()-start
                    count,blocks,prefix,index,total=map(int,fields[:5])
                    if count!=n or fields[5]!=expected or total!=dest.stat().st_size or total!=prefix+index+24:
                        raise RuntimeError("scale physical identity")
                    start=time.perf_counter()
                    lines=call(dest,n,query=" ".join(map(str,ordinals)))
                    verify_seconds=time.perf_counter()-start
                    if lines[0]!=f"2 {n} {expected}" or len(lines)!=1+len(ordinals):
                        raise RuntimeError("scale native full verification")
                    for i,line in zip(ordinals,lines[1:]):
                        parts=line.split()
                        if int(parts[-2])!=0 or bytes.fromhex(parts[-1])!=note(i):
                            raise RuntimeError("scale ordinal inverse")
                    if digest(source)!=before:raise RuntimeError("scale source changed")
                    audit=call("--audit-ghxo",dest,n)
                    summary=audit[0].split()
                    if len(summary)!=12 or summary[0]!="audit" or summary[-1]!=expected:
                        raise RuntimeError("scale audit identity")
                    an,ab,ar,ap,ah,am,ai,at,az,ix=map(int,summary[1:-1])
                    codecs=[]
                    for line in audit[1:]:
                        kind,tag,cb,cn,cr,cp,ch=line.split()
                        if kind!="codec":raise RuntimeError("scale codec report")
                        codecs.append(dict(tag=int(tag),blocks=int(cb),notes=int(cn),raw_bytes=int(cr),
                                           payload_bytes=int(cp),header_bytes=int(ch)))
                    if (an,ab,ar,ai,at,az,ix)!=(n,blocks,raw_bytes,index,24,total,int(fields[7])) or ap+ah+am!=prefix:
                        raise RuntimeError("scale audit totals")
                    for key,value in (("blocks",ab),("notes",an),("raw_bytes",ar),("payload_bytes",ap),("header_bytes",ah)):
                        if sum(c[key] for c in codecs)!=value:raise RuntimeError("scale codec totals")
                    if sum(c["notes"] for c in codecs if 43<=c["tag"]<=53)!=ix:
                        raise RuntimeError("scale indexed totals")
                    if policy=="force" and ix!=n:raise RuntimeError("incomplete indexed coverage")
                    row=dict(profile=profile,policy=policy,block_size=block_size,notes=n,blocks=blocks,
                             codecs=codecs,payload_bytes=ap,block_header_bytes=ah,prefix_other_bytes=am,
                             payload_bits_per_note=8*ap/n,fully_indexed=ix==n,
                             ghx_bytes=source.stat().st_size,prefix_bytes=prefix,index_bytes=index,
                             trailer_bytes=24,ghxo_bytes=total,bits_per_note=8*total/n,
                             indexed_blocks=int(fields[6]),indexed_notes=int(fields[7]),
                             import_seconds=import_seconds,build_seconds=build_seconds,
                             verify_and_query_seconds=verify_seconds,ordinal_samples=len(ordinals),
                             full_record_sha256=expected,archive_sha256=digest(dest))
                    report["rows"].append(row);print(json.dumps(row),flush=True)
                    (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
                    dest.unlink()
                source.unlink()
        report["best"]=min(report["rows"],key=lambda r:r["ghxo_bytes"])
        indexed=[r for r in report["rows"] if r["fully_indexed"]]
        if not indexed:raise RuntimeError("no fully indexed result")
        report["best_fully_indexed"]=min(indexed,key=lambda r:r["ghxo_bytes"])
        report["status"]="passed";src.unlink()
    except Exception as exc:
        report["error"]=str(exc);raise
    finally:
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
if __name__=="__main__":main()
