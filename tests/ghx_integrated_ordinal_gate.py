#!/usr/bin/env python3
"""Compare physical GHXO v1/v2 archives produced from actual fork GHX."""
import argparse
import hashlib
import json
from pathlib import Path
import random
import struct
import sys
from unittest.mock import patch

from ghx_research_gate import digest, run
from ghx_global_ordinal_gate import timed, sample_us

def fixture(path,n,case):
    rng=random.Random(92173);records=[];h=hashlib.sha256()
    with path.open("wb") as out:
        out.write(b'{"song":{"song":"integrated entropy","bpm":120,"keyCount":4,"notes":[{"mustHitSection":false,"sectionNotes":[')
        for i in range(n):
            if case=="alternating":note=b"[0,1,0]" if i%2==0 else b"[0,2,0]"
            elif case=="sparse":note=b"[0,2,0]" if i%97==1 else b"[0,1,0]"
            elif case=="ternary":note=(b"[0,0,0]",b"[0,1,0]",b"[0,2,0]")[i%3]
            elif case=="mixed" and i<n//2:note=b"[0,1,0]" if i%2==0 else b"[0,2,0]"
            else:note=f"[{i*3},{rng.randrange(4)},0]".encode()
            if i:out.write(b",")
            out.write(note);records.append((0,note))
            h.update(struct.pack("<II",0,len(note)));h.update(note)
        out.write(b']}]}}')
    return records,h.hexdigest()

def rejects(fn):
    try:fn()
    except (ValueError,EOFError,IndexError):return
    raise RuntimeError("invalid input accepted")

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--engine",required=True,type=Path)
    p.add_argument("--upstream",required=True,type=Path)
    p.add_argument("--out",required=True,type=Path)
    p.add_argument("--notes",type=int,default=20000)
    p.add_argument("--queries",type=int,default=128)
    p.add_argument("--cases",nargs="+",choices=("alternating","sparse","mixed","unique"),default=["alternating","sparse","mixed","unique"])
    a=p.parse_args()
    if not 4096<=a.notes<=100000 or not 1<=a.queries<=10000:p.error("bounded research budget")
    sys.path.insert(0,str(a.upstream.resolve()))
    import ghx
    import ghx_paged as paged
    import validate_paged
    import embedded_ordinal_index_research as v1
    import integrated_entropy_ordinal_research as v2
    import compact_entropy_index_research as compact
    import adaptive_entropy_index_research as adaptive
    root=a.out.resolve();root.mkdir(parents=True)
    editor=a.engine.resolve()/"ghx-edit";n=a.notes
    report={"status":"incomplete","research_only":True,"notes":n,"rows":[],
            "timing_scope":"Python verified file-backed lookup; not C++ or gameplay"}
    try:
        for case in a.cases:
            folder=root/case;folder.mkdir()
            source=folder/"source.json";records,expected=fixture(source,n,case)
            for layout in ("plain","grouped"):
                archive=folder/f"{layout}.ghx"
                args=["--profile","fast","--block-size",16384,"--page-rows",16,"--compact-blocks"]
                if layout=="grouped":args+=["--directory-groups",64]
                run(editor,"--max-notes",n,source,"import-json",archive,*args,timeout=900)
                before=digest(archive);validated=validate_paged.validate(archive,n)
                if validated["actual_notes"]!=n or validated["record_sha256"]!=expected:raise RuntimeError("native source mismatch")
                with paged.PagedReader(archive) as reader:
                    root_metadata=ghx.encode_json(reader.root_chart)
                for local in (256,4096):
                    stride=local
                    ordinals={0,n-1}
                    for i in range(stride,n,stride):ordinals.update((i-1,i))
                    rng=random.Random(127)
                    ordinals=sorted(ordinals)+[rng.randrange(n) for _ in range(a.queries)]
                    def exact(i,value):
                        if records[i]!=value:raise RuntimeError("wrong ordinal record")
                    wrapped=folder/"v1.ghxo"
                    b1,t1=timed(lambda:v1.embed(archive,wrapped,stride,n))
                    base,bopen=timed(lambda:v1.View(wrapped,n))
                    with base:
                        blookup,_=sample_us(base.record_at,ordinals,exact)
                    base_size=wrapped.stat().st_size
                    if base_size!=b1["embedded_bytes"]:raise RuntimeError("v1 accounting")
                    for force in (False,True):
                        output=folder/"v2.ghxo"
                        built,build_time=timed(lambda:v2.build(archive,output,stride,local,n,force))
                        prefix,index=v2.extent(output);physical=output.stat().st_size
                        if (built["notes"]!=n or built["record_sha256"]!=expected or built["prefix_bytes"]!=prefix or
                            built["index_bytes"]!=index or built["total_bytes"]!=physical or physical!=prefix+index+v2.TRAILER.size):
                            raise RuntimeError("v2 physical accounting")
                        view,open_time=timed(lambda:v2.View(output,n))
                        with view:
                            if view.record_hash.hex()!=expected or ghx.encode_json(view.reader.root_chart)!=root_metadata:
                                raise RuntimeError("v2 chart identity")
                            # Independently enumerate physical blocks and their exact record ranges.
                            ordered=hashlib.sha256();first=0;indexed=[];ordinary=[];tags={}
                            for block in range(view.reader.block_count):
                                tag,count,size,checksum,payload=view.reader.block_payload(block)
                                raw=v2.TAGS[tag].decode(payload,size) if tag in v2.TAGS else view.reader.decode_payload(tag,payload,size)
                                if ghx.digest(raw)!=checksum:raise RuntimeError("block checksum")
                                ordered.update(raw);tags[str(tag)]=tags.get(str(tag),0)+1
                                (indexed if tag in v2.TAGS else ordinary).append((first,first+count))
                                first+=count
                            if first!=n or ordered.hexdigest()!=expected or sum(b-a for a,b in indexed)!=built["indexed_notes"] or len(indexed)!=built["indexed_blocks"]:
                                raise RuntimeError("v2 independent record accounting")
                            if case=="unique" and indexed:raise RuntimeError("ineligible unique chart indexed")
                            if force and case in ("alternating","sparse") and built["indexed_notes"]!=n:
                                raise RuntimeError("forced eligible blocks missing")
                            view.cached=None;view.entropy_cache=None;view.page_cache=None
                            lookup,_=sample_us(view.record_at,ordinals,exact)
                            # Include first/last of every indexed block; force cold local-cache
                            # misses as well as ordinary random accesses. No full expansion allowed.
                            selected=sorted({i for a,b in indexed for i in (a,b-1)}|
                                            {i for i in ordinals if any(a<=i<b for a,b in indexed)})
                            selective=None
                            if selected:
                                view.cached=None;view.entropy_cache=None;view.page_cache=None
                                with patch.object(view.reader,"decode_payload",side_effect=AssertionError("full ordinary expansion")), \
                                     patch.object(compact.View,"verify",side_effect=AssertionError("full compact expansion")), \
                                     patch.object(adaptive.View,"verify",side_effect=AssertionError("full adaptive expansion")):
                                    def cold(i):
                                        view.entropy_cache=None
                                        return view.record_at(i)
                                    selective,_=sample_us(cold,selected,exact)
                                if view.cached is not None:raise RuntimeError("decoded cache populated by indexed lookup")
                            for i in (-1,n):rejects(lambda:view.record_at(i))
                        bad=folder/"bad.ghxo";wire=output.read_bytes()
                        for damaged in (wire[:-1],wire+b"\0",wire[:-v2.TRAILER.size]+bytes([0])+wire[-v2.TRAILER.size+1:]):
                            bad.write_bytes(damaged)
                            def open_bad():
                                with v2.View(bad,n):pass
                            rejects(open_bad)
                        bad.unlink()
                        rejects(lambda:v2.View(output,n-1))
                        if digest(archive)!=before:raise RuntimeError("original native archive changed")
                        row=dict(case=case,layout=layout,notes=n,global_stride=stride,local_stride=local,
                                 force_indexed=force,source_bytes=archive.stat().st_size,
                                 v1_bytes=base_size,v2_bytes=physical,prefix_bytes=prefix,index_bytes=index,
                                 trailer_bytes=v2.TRAILER.size,v2_bits_per_note=8*physical/n,
                                 v2_saving_vs_v1_bytes=base_size-physical,indexed_notes=built["indexed_notes"],
                                 indexed_blocks=built["indexed_blocks"],block_tags=tags,record_sha256=expected,
                                 v1_build_seconds=t1,v1_open_seconds=bopen,v1_lookup=blookup,
                                 v2_build_seconds=build_time,v2_open_seconds=open_time,v2_lookup=lookup,
                                 selective_cold_queries=len(selected),selective_cold_lookup=selective,
                                 local_symbol_bound=local,global_header_bound=stride)
                        report["rows"].append(row);print(json.dumps(row),flush=True)
                        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
                        output.unlink()
                    wrapped.unlink()
                archive.unlink()
        report["status"]="passed"
    except Exception as exc:
        report["error"]=str(exc);raise
    finally:
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
if __name__=="__main__":
    main()
