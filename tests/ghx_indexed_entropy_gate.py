#!/usr/bin/env python3
"""Measure verified ordinal access on real fork blocks; research tags 42/43.

All timings are Python research timings, not native gameplay latency.
"""
import argparse
import hashlib
import json
from pathlib import Path
import random
import statistics
import sys
import time
import tracemalloc

from ghx_research_gate import digest, run
from ghx_binary_entropy_gate import fixture

CASES=("alternating","sparse","bursty","random")

def measured_lookup(view, ordinals, records):
    samples=[]
    for i in ordinals:
        start=time.perf_counter_ns()
        value=view.record_at(i)
        samples.append(time.perf_counter_ns()-start)
        if value!=records[i]:
            raise RuntimeError("ordinal record mismatch")
    return dict(median_us=statistics.median(samples)/1000,
                p95_us=sorted(samples)[(95*len(samples)+99)//100-1]/1000,
                max_us=max(samples)/1000)

def verify(view_type,wire,raw):
    start=time.perf_counter()
    view=view_type(wire,len(raw))
    parse=time.perf_counter()-start
    try:
        view.record_at(0)
    except ValueError:
        pass
    else:
        raise RuntimeError("unverified view served a record")
    start=time.perf_counter()
    restored=view.verify()
    elapsed=time.perf_counter()-start
    if restored!=raw:
        raise RuntimeError("indexed inverse mismatch")
    del restored
    # Separate allocation measurement so tracemalloc does not distort timing.
    tracemalloc.start()
    try:
        another=view_type(wire,len(raw))
        result=another.verify()
        current,peak=tracemalloc.get_traced_memory()
        if result!=raw:
            raise RuntimeError("allocation sample inverse mismatch")
        del result
        retained,_=tracemalloc.get_traced_memory()
        del another
    finally:
        tracemalloc.stop()
    return view,dict(parse_seconds=parse,verify_seconds=elapsed,
                     python_traced_peak_bytes=peak,python_traced_retained_bytes=retained)

def compare(raw,payload,records,indexed,compact,query_count):
    options=indexed.candidates(raw)
    if not options:
        return []
    rows=len(records)
    rng=random.Random(92173)
    results=[]
    for stride in indexed.STRIDES:
        pairs=[]
        for wire,info in options:
            if info["checkpoint_stride"]!=stride:
                continue
            packed,meta=compact.compact(wire,len(raw))
            pairs.append((wire,packed,meta))
        if not pairs:
            raise RuntimeError("missing stride")
        old,packed,meta=min(pairs,key=lambda p:(len(p[1]),p[1]))
        old_view,old_cost=verify(indexed.View,old,raw)
        new_view,new_cost=verify(compact.View,packed,raw)
        if old_view.body!=new_view.body or old_view.rows!=rows or new_view.rows!=rows:
            raise RuntimeError("checkpoint comparison changed entropy body or record count")
        points=(rows-1)//stride
        width=31+(len(new_view.stream)-4).bit_length()+new_view.ctx
        expected_bytes=(points*width+7)//8
        if (len(old_view.index)!=points*9 or len(new_view.index)!=expected_bytes or
            len(old)-len(packed)!=points*9-expected_bytes or len(packed)>len(old)):
            raise RuntimeError("checkpoint cost mismatch")
        # Fixed seeded random queries plus boundaries. Identical query order
        # and identical body in both views; no timing includes verification.
        boundary={0,rows-1}
        for i in range(stride,rows,stride):
            boundary.update((i-1,i))
        ordinals=sorted(boundary)+[rng.randrange(rows) for _ in range(query_count)]
        old_time=measured_lookup(old_view,ordinals,records)
        new_time=measured_lookup(new_view,ordinals,records)
        for v in (old_view,new_view):
            for bad in (-1,rows):
                try:
                    v.record_at(bad)
                except IndexError:
                    pass
                else:
                    raise RuntimeError("out-of-range lookup succeeded")
        # A nonempty compact index must reject a bit-flipped checkpoint
        # after full sequential verification, even if its fields look valid.
        if points:
            bad=bytearray(packed)
            bad[8+len(new_view.body)]^=1
            try:
                compact.View(bytes(bad),len(raw)).verify()
            except ValueError:
                pass
            else:
                raise RuntimeError("corrupt compact checkpoint accepted")
        results.append(dict(stride=stride,notes=rows,queries=len(ordinals),
                            guaranteed_max_symbol_steps=stride,
                            measured_max_requested_symbol_steps=max(i%stride+1 for i in ordinals),
                            native_payload_bytes=len(payload),body_bytes=len(new_view.body),
                            old_payload_bytes=len(old),compact_payload_bytes=len(packed),
                            best_old_payload_bytes=min(len(w) for w,_,_ in pairs),
                            old_checkpoint_bytes=len(old_view.index),compact_checkpoint_bytes=len(new_view.index),
                            checkpoint_width_bits=width,checkpoint_count=points,
                            paired_saving_bytes=len(old)-len(packed),
                            compact_payload_bits_per_note=8*len(packed)/rows,
                            ordinary_indexed_cost=old_cost,compact_indexed_cost=new_cost,
                            ordinary_lookup=old_time,compact_lookup=new_time))
    return results

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--engine",required=True,type=Path)
    p.add_argument("--upstream",required=True,type=Path)
    p.add_argument("--out",required=True,type=Path)
    p.add_argument("--notes",type=int,default=20000)
    p.add_argument("--queries",type=int,default=128)
    p.add_argument("--cases",nargs="+",choices=CASES,default=CASES)
    p.add_argument("--profile",choices=("fast","balanced","max","absolute"),default="absolute")
    a=p.parse_args()
    if not 4096<=a.notes<=100000 or not 1<=a.queries<=10000:
        p.error("bounded research budget")
    sys.path.insert(0,str(a.upstream.resolve()))
    import ghx_paged as paged
    import validate_paged
    import record_dictionary_research as base
    import indexed_binary_entropy_research as indexed
    import compact_entropy_index_research as compact
    root=a.out.resolve();root.mkdir(parents=True)
    editor=a.engine.resolve()/"ghx-edit"
    report={"status":"incomplete","research_only":True,"notes":a.notes,"profile":a.profile,
            "timing_scope":"Python in-memory verified lookup; no native gameplay measurements",
            "memory_scope":"Python allocations traced during separate parse and full verification; excludes input payload and process RSS",
            "rows":[],"archives":[]}
    try:
        for case in a.cases:
            folder=root/case;folder.mkdir()
            src=folder/"source.json";expected,_=fixture(src,a.notes,case)
            archive=folder/"native.ghx"
            run(editor,"--max-notes",a.notes,src,"import-json",archive,
                "--profile",a.profile,"--block-size",8388608,"--page-rows",16,
                "--compact-blocks","--directory-groups",64,timeout=1800)
            before=digest(archive);v=validate_paged.validate(archive,a.notes)
            if v["actual_notes"]!=a.notes or v["record_sha256"]!=expected:
                raise RuntimeError("native source mismatch")
            seen=covered=0;ordered=hashlib.sha256()
            with paged.PagedReader(archive) as reader:
                for i in range(reader.block_count):
                    codec,rows,size,checksum,payload=reader.block_payload(i)
                    raw=reader.decode_payload(codec,payload,size)
                    if hashlib.sha256(raw).digest()!=checksum:
                        raise RuntimeError("raw block checksum")
                    records=list(base.records(raw))
                    if len(records)!=rows:
                        raise RuntimeError("record count")
                    seen+=rows;ordered.update(raw)
                    options=compare(raw,payload,records,indexed,compact,a.queries)
                    if options:covered+=rows
                    for row in options:
                        row.update(case=case,block=i,native_codec=codec)
                        report["rows"].append(row);print(json.dumps(row),flush=True)
                        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
            if seen!=a.notes or ordered.hexdigest()!=expected or digest(archive)!=before:
                raise RuntimeError("archive source identity")
            if covered!=a.notes:
                raise RuntimeError("fixture did not exercise all binary notes")
            exported=folder/"export.json"
            run(editor,"--max-notes",a.notes,archive,"export-json",exported)
            if digest(exported)!=digest(src):
                raise RuntimeError("ordinary export mismatch")
            exported.unlink()
            report["archives"].append(dict(case=case,notes=seen,eligible_notes=covered,
                actual_ghx_bytes=archive.stat().st_size,actual_ghx_bits_per_note=8*archive.stat().st_size/seen,
                record_sha256=expected,production_candidate=False))
        report["status"]="passed"
    except Exception as exc:
        report["error"]=str(exc);raise
    finally:
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")

if __name__=="__main__":
    main()
