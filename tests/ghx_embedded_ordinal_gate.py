#!/usr/bin/env python3
"""Actual GHXO v1 single-file wrapper over native fork archives."""
import argparse
import hashlib
import json
from pathlib import Path
import random
import sys
import time

from ghx_research_gate import digest, run
from ghx_global_ordinal_gate import fixture, timed, sample_us, expect_failure

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--engine",required=True,type=Path)
    p.add_argument("--upstream",required=True,type=Path)
    p.add_argument("--out",required=True,type=Path)
    p.add_argument("--notes",type=int,default=20000)
    p.add_argument("--queries",type=int,default=128)
    a=p.parse_args()
    if not 4096<=a.notes<=100000 or not 1<=a.queries<=10000:
        p.error("bounded research budget")
    sys.path.insert(0,str(a.upstream.resolve()))
    import embedded_ordinal_index_research as embedded
    import compressed_ordinal_index_research as compressed
    import ordinal_index_research as old
    import validate_paged
    root=a.out.resolve();root.mkdir(parents=True)
    editor=a.engine.resolve()/"ghx-edit";n=a.notes
    report={"status":"incomplete","research_only":True,"notes":n,"rows":[],
            "timing_scope":"Python file-backed verified in-place access, potentially warm OS cache; not gameplay"}
    try:
        for case in ("identical","variable","mixed_sections"):
            folder=root/case;folder.mkdir()
            source=folder/"source.json";records,expected=fixture(source,n,case)
            for layout in ("plain","grouped"):
                archive=folder/f"{layout}.ghx"
                args=["--profile","fast","--block-size",1024,"--page-rows",16,"--compact-blocks"]
                if layout=="grouped":args+=["--directory-groups",64]
                run(editor,"--max-notes",n,source,"import-json",archive,*args,timeout=900)
                before=digest(archive);v=validate_paged.validate(archive,n)
                if v["actual_notes"]!=n or v["record_sha256"]!=expected:raise RuntimeError("native source identity")
                archive_size=archive.stat().st_size
                for stride in old.STRIDES:
                    sidecar=folder/"index.ghoi";wrapper=folder/"wrapped.ghxo"
                    extracted=folder/"extracted.ghx";bad=folder/"bad.ghxo"
                    standalone,side_build=timed(lambda:compressed.build(archive,sidecar,stride,n))
                    built,build=timed(lambda:embedded.embed(archive,wrapper,stride,n))
                    index_size=sidecar.stat().st_size;size=wrapper.stat().st_size
                    if (built["archive_sha256"]!=before or built["record_sha256"]!=expected or
                        built["embedded_bytes"]!=size or built["archive_bytes"]!=archive_size or
                        built["index_bytes"]!=index_size or built["trailer_bytes"]!=embedded.TRAILER.size or
                        size!=archive_size+index_size+embedded.TRAILER.size or
                        embedded.extent(wrapper)!=(archive_size,index_size)):
                        raise RuntimeError("physical GHXO accounting")
                    # Compare all three physical slices, not just logical note identity.
                    with wrapper.open("rb") as f:
                        if f.read(archive_size)!=archive.read_bytes() or f.read(index_size)!=sidecar.read_bytes():
                            raise RuntimeError("embedded bytes differ")
                        if f.read()!=embedded.TRAILER.pack(embedded.MAGIC,embedded.VERSION,archive_size,index_size):
                            raise RuntimeError("trailer mismatch")
                    boundary={0,n-1}
                    for i in range(stride,n,stride):boundary.update((i-1,i))
                    rng=random.Random(92173)
                    ordinals=sorted(boundary)+[rng.randrange(n) for _ in range(a.queries)]
                    def located(i,result):
                        block,first,count,steps=result
                        if not (first<=i<first+count and 1<=steps<=stride):
                            raise RuntimeError("locator bound")
                    def exact(i,result):
                        if result!=records[i]:raise RuntimeError("ordinal record differs")
                    def measure(view):
                        if view.total!=n or view.stride!=stride:raise RuntimeError("view counters")
                        view.page_cache=None
                        locate,locs=sample_us(view.locate,ordinals,located)
                        view.cached=None;view.page_cache=None
                        record,_=sample_us(view.record_at,ordinals,exact)
                        middle=n//2;exact(middle,view.record_at(middle))
                        cached,_=sample_us(view.record_at,[middle]*len(ordinals),exact)
                        for i in (-1,n):expect_failure(lambda:view.record_at(i))
                        return dict(locate=locate,record=record,cached=cached,max_headers=max(x[3] for x in locs)),locs
                    x,xopen=timed(lambda:compressed.View(archive,sidecar,n))
                    with x:
                        side,sl=measure(x)
                    y,yopen=timed(lambda:embedded.View(wrapper,n))
                    with y:
                        if y.archive_hash.hex()!=before or y.record_hash.hex()!=expected:
                            raise RuntimeError("embedded source binding")
                        wrapped,wl=measure(y)
                    if sl!=wl:raise RuntimeError("embedded locator mismatch")
                    recovered,extract_seconds=timed(lambda:embedded.extract(wrapper,extracted,n))
                    if (recovered["record_sha256"]!=expected or extracted.stat().st_size!=archive_size or
                        digest(extracted)!=before or extracted.read_bytes()!=archive.read_bytes()):
                        raise RuntimeError("exact extraction mismatch")
                    export=folder/"export.json"
                    run(editor,"--max-notes",n,extracted,"export-json",export,timeout=900)
                    if digest(source)!=digest(export):raise RuntimeError("native export mismatch")
                    export.unlink()
                    # Reseal index directory damage so the digest is not the only check.
                    original=wrapper.read_bytes();damaged=bytearray(original)
                    entries=(n+stride-1)//stride;pages=(entries+compressed.PAGE_ROWS-1)//compressed.PAGE_ROWS
                    end=archive_size+index_size;directory=end-old.DIGEST-(pages+1)*8
                    damaged[directory]^=1
                    damaged[end-old.DIGEST:end]=hashlib.sha256(damaged[archive_size+old.HEADER.size:end-old.DIGEST]).digest()
                    def invalid(data):
                        bad.write_bytes(data)
                        def open_bad():
                            with embedded.View(bad,n):pass
                        expect_failure(open_bad)
                    invalid(damaged)
                    invalid(original[:-1])
                    invalid(original+b"\0")
                    damaged=bytearray(original);damaged[-embedded.TRAILER.size]^=1
                    invalid(damaged)
                    bad.unlink()
                    # Publishing to an existing destination must fail, preserve its bytes.
                    wrapper_hash=digest(wrapper)
                    expect_failure(lambda:embedded.embed(archive,wrapper,stride,n))
                    expect_failure(lambda:embedded.extract(wrapper,extracted,n))
                    if digest(wrapper)!=wrapper_hash or digest(extracted)!=before or digest(archive)!=before:
                        raise RuntimeError("source or destination mutated")
                    row=dict(case=case,layout=layout,notes=n,stride=stride,queries=len(ordinals),
                             archive_bytes=archive_size,index_bytes=index_size,trailer_bytes=embedded.TRAILER.size,
                             sidecar_combined_bytes=archive_size+index_size,embedded_bytes=size,
                             actual_bits_per_note=8*size/n,archive_sha256=before,record_sha256=expected,
                             sidecar_build_seconds=side_build,embedded_build_seconds=build,
                             sidecar_open_seconds=xopen,embedded_open_seconds=yopen,
                             extraction_seconds=extract_seconds,sidecar=side,embedded=wrapped,
                             guaranteed_max_headers=stride,exact_extraction=True,corruptions_rejected=4)
                    report["rows"].append(row);print(json.dumps(row),flush=True)
                    (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
                    extracted.unlink();wrapper.unlink();sidecar.unlink()
                archive.unlink()
        report["status"]="passed"
    except Exception as exc:
        report["error"]=str(exc);raise
    finally:
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
if __name__=="__main__":
    main()
