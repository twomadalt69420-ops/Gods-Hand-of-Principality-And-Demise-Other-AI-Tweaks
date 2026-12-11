#!/usr/bin/env python3
"""Measure actual GHX + GHO1/GHO2 using identical verified native archives."""
import argparse
import hashlib
import json
from pathlib import Path
import random
import statistics
import struct
import sys
import time

from ghx_research_gate import digest, run

CASES=("identical","variable","mixed_sections")

def fixture(path,n,kind):
    rng=random.Random(92173)
    records=[];ordered=hashlib.sha256()
    sections=4 if kind=="mixed_sections" else 1
    with path.open("wb") as out:
        out.write(b'{"song":{"song":"ordinal index","bpm":120,"keyCount":4,"notes":[')
        for section in range(sections):
            if section:out.write(b",")
            out.write(b'{"mustHitSection":false,"sectionNotes":[')
            start=section*n//sections;end=(section+1)*n//sections
            for i in range(start,end):
                if i>start:out.write(b",")
                if kind=="identical":
                    note=b"[0,1,0]"
                else:
                    note=b'[%d,%d,%d,"%s"]'%(i*3,i%4,i%9,b"x"*rng.randrange(1,65))
                out.write(note);ordered.update(struct.pack("<II",section,len(note)));ordered.update(note)
                records.append((section,note))
            out.write(b"]}")
        out.write(b"]}}")
    return records,ordered.hexdigest()

def timed(fn):
    start=time.perf_counter();value=fn()
    return value,time.perf_counter()-start

def sample_us(fn,ordinals,check):
    samples=[];results=[]
    for i in ordinals:
        start=time.perf_counter_ns();value=fn(i);samples.append(time.perf_counter_ns()-start)
        check(i,value);results.append(value)
    return dict(mean_us=statistics.mean(samples)/1000,
                median_us=statistics.median(samples)/1000,
                p95_us=sorted(samples)[(95*len(samples)+99)//100-1]/1000,
                max_us=max(samples)/1000),results

def expect_failure(fn):
    try:fn()
    except (ValueError,IndexError):
        return
    raise RuntimeError("invalid ordinal index accepted")

def check_index(module,archive,index,n,records,expected,stride,ordinals):
    view,open_seconds=timed(lambda:module.View(archive,index,n))
    with view as v:
        if v.total!=n or v.stride!=stride:raise RuntimeError("view counters")
        def located(i,result):
            block,first,count,steps=result
            if not (0<=block<v.blocks and first<=i<first+count and 1<=steps<=stride):
                raise RuntimeError("ordinal locator bound")
        def record(i,result):
            if result!=records[i]:raise RuntimeError("ordinal record mismatch")
        if hasattr(v,"page_cache"):v.page_cache=None
        locate,locations=sample_us(v.locate,ordinals,located)
        v.cached=None
        if hasattr(v,"page_cache"):v.page_cache=None
        lookup,_=sample_us(v.record_at,ordinals,record)
        middle=n//2;record(middle,v.record_at(middle))
        cached,_=sample_us(v.record_at,[middle]*len(ordinals),record)
        for i in (-1,n):
            expect_failure(lambda:v.locate(i))
            expect_failure(lambda:v.record_at(i))
        return dict(open_seconds=open_seconds,locate=locate,record=lookup,cached=cached,
                    max_headers=max(x[3] for x in locations),blocks=v.blocks,
                    pages=getattr(v,"pages",None)),locations

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--engine",required=True,type=Path)
    p.add_argument("--upstream",required=True,type=Path)
    p.add_argument("--out",required=True,type=Path)
    p.add_argument("--notes",type=int,default=20000)
    p.add_argument("--queries",type=int,default=128)
    p.add_argument("--targets",nargs="+",type=int,default=[1024,65536])
    p.add_argument("--cases",nargs="+",choices=CASES,default=CASES)
    a=p.parse_args()
    if not 4096<=a.notes<=100000 or not 1<=a.queries<=10000 or any(not 1<=t<=8388608 for t in a.targets):
        p.error("bounded research budget")
    sys.path.insert(0,str(a.upstream.resolve()))
    import ordinal_index_research as old
    import compressed_ordinal_index_research as compact
    import validate_paged
    root=a.out.resolve();root.mkdir(parents=True)
    editor=a.engine.resolve()/"ghx-edit";n=a.notes
    report={"status":"incomplete","research_only":True,"notes":n,"rows":[],
            "timing_scope":"Python verified file-backed lookup; warm OS cache possible; no gameplay or native latency claim"}
    try:
        for case in a.cases:
            folder=root/case;folder.mkdir()
            source=folder/"source.json";records,expected=fixture(source,n,case)
            for target in a.targets:
                for layout in ("plain","grouped"):
                    archive=folder/f"{target}-{layout}.ghx"
                    args=["--profile","fast","--block-size",target,"--page-rows",16,"--compact-blocks"]
                    if layout=="grouped":args+=["--directory-groups",64]
                    run(editor,"--max-notes",n,source,"import-json",archive,*args,timeout=900)
                    before=digest(archive);validated=validate_paged.validate(archive,n)
                    if validated["actual_notes"]!=n or validated["record_sha256"]!=expected:
                        raise RuntimeError("native source mismatch")
                    export=folder/"export.json"
                    run(editor,"--max-notes",n,archive,"export-json",export,timeout=900)
                    if digest(source)!=digest(export):raise RuntimeError("native export mismatch")
                    export.unlink()
                    archive_bytes=archive.stat().st_size
                    for stride in old.STRIDES:
                        prior=folder/"old.ghoi";index=folder/"compact.ghoi"
                        a1,old_build=timed(lambda:old.build(archive,prior,stride,n))
                        a2,new_build=timed(lambda:compact.build(archive,index,stride,n))
                        for r,path in ((a1,prior),(a2,index)):
                            if (r["record_sha256"]!=expected or r["archive_sha256"]!=before or
                                r["notes"]!=n or r["index_bytes"]!=path.stat().st_size):
                                raise RuntimeError("index identity or physical size")
                        entries=(n+stride-1)//stride
                        if (a1["index_entries"]!=entries or a2["index_entries"]!=entries or
                            a1["index_bytes"]!=old.HEADER.size+entries*old.ENTRY.size+old.DIGEST or
                            a2["old_index_bytes"]!=a1["index_bytes"]):
                            raise RuntimeError("index accounting")
                        boundary={0,n-1}
                        for i in range(stride,n,stride):boundary.update((i-1,i))
                        rng=random.Random(127)
                        ordinals=sorted(boundary)+[rng.randrange(n) for _ in range(a.queries)]
                        x,lx=check_index(old,archive,prior,n,records,expected,stride,ordinals)
                        y,ly=check_index(compact,archive,index,n,records,expected,stride,ordinals)
                        if lx!=ly:raise RuntimeError("different global locators")
                        # Corrupt locator data and recompute its unkeyed digest.
                        # A checksum alone cannot replace independent locator replay.
                        damaged=bytearray(prior.read_bytes())
                        damaged[old.HEADER.size]^=1
                        damaged[-old.DIGEST:]=hashlib.sha256(damaged[old.HEADER.size:-old.DIGEST]).digest()
                        bad=folder/"bad.ghoi";bad.write_bytes(damaged)
                        def invalid_old():
                            with old.View(archive,bad,n):pass
                        expect_failure(invalid_old)
                        # Reseal a modified GHO2 directory offset; require full verification.
                        damaged=bytearray(index.read_bytes())
                        pages=(entries+compact.PAGE_ROWS-1)//compact.PAGE_ROWS
                        directory=len(damaged)-old.DIGEST-(pages+1)*8
                        damaged[directory]^=1
                        damaged[-old.DIGEST:]=hashlib.sha256(damaged[old.HEADER.size:-old.DIGEST]).digest()
                        bad.write_bytes(damaged)
                        def invalid_compact():
                            with compact.View(archive,bad,n):pass
                        expect_failure(invalid_compact);bad.unlink()
                        best=min(a1["index_bytes"],a2["index_bytes"])
                        row=dict(case=case,notes=n,target=target,layout=layout,stride=stride,
                                 entries=entries,queries=len(ordinals),archive_sha256=before,
                                 record_sha256=expected,archive_bytes=archive_bytes,
                                 gho1_bytes=a1["index_bytes"],gho2_bytes=a2["index_bytes"],
                                 selected="GHO2" if a2["index_bytes"]<a1["index_bytes"] else "GHO1",
                                 combined_bytes=archive_bytes+best,combined_bits_per_note=8*(archive_bytes+best)/n,
                                 page_modes=a2["page_modes"],gho1_build_seconds=old_build,
                                 gho2_build_seconds=new_build,gho1=x,gho2=y,
                                 guaranteed_max_headers=stride,resealed_corruption_rejected=True)
                        report["rows"].append(row);print(json.dumps(row),flush=True)
                        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
                        prior.unlink();index.unlink()
                    if digest(archive)!=before:raise RuntimeError("archive changed during index evaluation")
                    archive.unlink()
        report["status"]="passed"
    except Exception as exc:
        report["error"]=str(exc);raise
    finally:
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
if __name__=="__main__":
    main()
