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
        for profile in ("fast","absolute"):
            for block_size in (262144,8388608):
                source=root/"source.ghx";dest=root/"trial.ghxo"
                start=time.perf_counter()
                run(editor,"--max-notes",n,src,"import-json",source,"--profile",profile,
                    "--block-size",block_size,"--page-rows",16,"--compact-blocks",timeout=18000)
                import_seconds=time.perf_counter()-start;before=digest(source)
                start=time.perf_counter()
                fields=call("--embed-v2",source,dest,4096,4096,n,"minimum")[0].split()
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
                row=dict(profile=profile,block_size=block_size,notes=n,blocks=blocks,
                         ghx_bytes=source.stat().st_size,prefix_bytes=prefix,index_bytes=index,
                         trailer_bytes=24,ghxo_bytes=total,bits_per_note=8*total/n,
                         indexed_blocks=int(fields[6]),indexed_notes=int(fields[7]),
                         import_seconds=import_seconds,build_seconds=build_seconds,
                         verify_and_query_seconds=verify_seconds,ordinal_samples=len(ordinals),
                         full_record_sha256=expected,archive_sha256=digest(dest))
                report["rows"].append(row);print(json.dumps(row),flush=True)
                (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
                source.unlink();dest.unlink()
        report["best"]=min(report["rows"],key=lambda r:r["ghxo_bytes"])
        report["status"]="passed";src.unlink()
    except Exception as exc:
        report["error"]=str(exc);raise
    finally:
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
if __name__=="__main__":main()
