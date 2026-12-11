#!/usr/bin/env python3
"""Evaluate experimental codecs/envelopes on actual fork-generated GHX.
Research cost estimates are never installed in the engine or published as GHX.
"""
import argparse
import hashlib
import json
from pathlib import Path
import random
import struct
import subprocess
import sys
import time

CASES = ("identical", "stacks", "periodic", "irregular", "skewed", "correlated")

def digest(path):
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()

def fixture(path, n, kind):
    rng = random.Random(479)
    h = hashlib.sha256()
    with path.open("wb") as out:
        out.write(b'{"song":{"song":"research gate","bpm":120,"keyCount":4,"notes":[{"mustHitSection":false,"sectionNotes":[')
        for i in range(n):
            if kind == "identical":
                row = [0,1,0,"Normal"]
            elif kind == "stacks":
                row = [i//2048*10,(i//512)%4,0,"Normal"]
            elif kind == "periodic":
                row = [i//128*256+(i%128)*2,i%4,i%8,"Normal"]
            elif kind == "irregular":
                row = [i*2+rng.randrange(2),rng.randrange(8),rng.randrange(1024),"Normal"]
            elif kind == "skewed":
                row = [i//2048*10,1,0 if i%997 else rng.randrange(1024),"Normal"]
            else:
                lane=i%4
                row = [(i//4)*125,lane,rng.choice((0,0,0,1,2,3,4)) if lane==0 else lane*25,"kind"+str(lane)]
            note = json.dumps(row,separators=(",",":")).encode("ascii")
            if i:
                out.write(b",")
            out.write(note)
            h.update(struct.pack("<II",0,len(note)))
            h.update(note)
        out.write(b']},{"mustHitSection":false,"sectionNotes":[]}]}}')
    return h.hexdigest()

def run(*args,timeout=300):
    p = subprocess.run([str(x) for x in args],capture_output=True,timeout=timeout)
    if p.returncode:
        raise RuntimeError(f"{args}: {p.stderr.decode(errors='replace')[-4000:]}")
    return p.stdout

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--engine",required=True,type=Path)
    p.add_argument("--upstream",required=True,type=Path)
    p.add_argument("--out",required=True,type=Path)
    p.add_argument("--notes",type=int,default=1500)
    p.add_argument("--cases",nargs="+",choices=CASES,default=CASES)
    p.add_argument("--profiles",nargs="+",choices=("fast","balanced","max","absolute"),default=["fast","absolute"])
    p.add_argument("--block-targets",nargs="+",type=int,default=[65536])
    p.add_argument("--context-shared",action="store_true")
    p.add_argument("--native-sweep",action="store_true",help="compare with a finite native GHX layout/model search")
    a = p.parse_args()
    if not 1<=a.notes<=100000 or any(not 1<=x<=8388608 for x in a.block_targets):
        p.error("invalid research budget")
    sys.path.insert(0,str(a.upstream.resolve()))
    import validate_paged
    import ghx_paged as paged
    import precision_research as order0
    import context_precision_research as contextual
    import shared_models_research as shared
    import redundancy_research as sequential
    import seekable_research as seekable

    root=a.out.resolve();root.mkdir(parents=True)
    editor=a.engine.resolve()/"ghx-edit"
    n=a.notes
    report={"notes":n,"status":"incomplete","research_only":True,"rows":[],"native_sweeps":[]}
    def verified(path,expected):
        result=validate_paged.validate(path,n)
        if result["actual_notes"]!=n or result["record_sha256"]!=expected:
            raise RuntimeError("record digest mismatch")
    try:
        for case in a.cases:
            folder=root/case;folder.mkdir()
            src=folder/"source.json";expected=fixture(src,n,case)
            for target in a.block_targets:
                for profile in a.profiles:
                    base=folder/f"{target}-{profile}.ghx"
                    start=time.perf_counter()
                    run(editor,"--max-notes",n,src,"import-json",base,
                        "--profile",profile,"--block-size",target,"--page-rows",16,
                        "--compact-blocks","--directory-groups",64)
                    elapsed=time.perf_counter()-start
                    verified(base,expected)
                    with paged.PagedReader(base) as r:
                        assert (r.revision,r.base_revision,r.grouped.width)==(8,4,64)
                        ids=sorted({0,r.block_count//2,r.block_count-1})
                        blocks={i:list(r.block_records(i)) for i in ids}
                    export=folder/"export.json"
                    run(editor,"--max-notes",n,base,"export-json",export)
                    assert digest(src)==digest(export)
                    export.unlink()
                    before=digest(base);actual=base.stat().st_size
                    row={"case":case,"profile":profile,"block_target":target,
                         "notes":n,"source_json_bytes":src.stat().st_size,
                         "actual_ghx_bytes":actual,"actual_ghx_sha256":before,
                         "record_sha256":expected,"engine_seconds":elapsed,
                         "research":{},"envelopes":[]}
                    for name,fn in (("order0",order0.evaluate),("contextual",contextual.evaluate),
                                    ("shared",lambda path,limit:shared.evaluate(path,limit,a.context_shared))):
                        start=time.perf_counter()
                        result=fn(base,n)
                        assert result["actual_notes"]==n and result["record_sha256"]==expected
                        assert result["source_bytes"]==actual and result["published_archive"] is False
                        result["seconds"]=time.perf_counter()-start
                        row["research"][name]=result
                    for label,module in (("GXR0",sequential),("GXS0",seekable)):
                        for width in (65536,1048576):
                            wrapped=folder/"research-envelope";restored=folder/"restored.ghx"
                            start=time.perf_counter()
                            result=module.pack(base,wrapped,width)
                            assert result["source_sha256"]==before and result["verified"]
                            assert result["bytes"]==wrapped.stat().st_size
                            if label=="GXS0":
                                with seekable.ByteReader(wrapped,actual) as stream:
                                    with seekable.reader(stream) as inner:
                                        for i in ids:
                                            assert list(inner.block_records(i))==blocks[i]
                                        result["selective_decoded_bytes"]=stream.decoded_bytes
                                        result["selective_decoded_chunks"]=stream.decoded_chunks
                                        assert sum(1 for _ in inner.records(n))==n
                                        assert stream.verify()==before
                            assert module.restore(wrapped,restored,actual)==before
                            assert digest(restored)==before
                            verified(restored,expected)
                            run(editor,"--max-notes",n,restored,"export-json",export)
                            assert digest(export)==digest(src)
                            export.unlink();wrapped.unlink();restored.unlink()
                            result.update(kind=label,width=width,seconds=time.perf_counter()-start)
                            row["envelopes"].append(result)
                    assert digest(base)==before
                    # Distinguish an estimated byte cost from actual supported GHX.
                    estimates=[row["research"][k]["selected_bytes"] for k in ("order0","contextual")]
                    estimates+=list(row["research"]["shared"]["selected_bytes"].values())
                    row["best_hypothetical_bytes"]=min([actual]+estimates)
                    row["best_research_envelope_bytes"]=min(x["bytes"] for x in row["envelopes"])
                    row["actual_ghx_bits_per_note"]=8*actual/n
                    row["best_hypothetical_bits_per_note"]=8*row["best_hypothetical_bytes"]/n
                    row["best_research_envelope_bits_per_note"]=8*row["best_research_envelope_bytes"]/n
                    row["production_candidate"]=False
                    report["rows"].append(row)
                    print(json.dumps(row),flush=True)
                    (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
            if a.native_sweep:
                # The grid includes every fixed baseline above (page rows 16,
                # flat sections, width 64, untrained, fixed segmentation).
                # Additional native layouts and trained banks may reduce the
                # total archive size without inventing a codec or wire tag.
                native=folder/"native-best.ghx"
                grid=["--block-sizes",",".join(map(str,sorted(set(a.block_targets)))),
                      "--page-targets","1,16,64","--section-targets","0,1",
                      "--group-targets","0,16,64,256","--profiles",",".join(sorted(set(a.profiles))),
                      "--train-models","--workers",2]
                start=time.perf_counter()
                stats=json.loads(run(editor,"--max-notes",n,src,"optimize-json",native,*grid,timeout=1800))
                elapsed=time.perf_counter()-start
                actual=native.stat().st_size
                case_rows=[row for row in report["rows"] if row["case"]==case]
                fixed=min(row["actual_ghx_bytes"] for row in case_rows)
                expected_candidates=len(set(a.block_targets))*len(set(a.profiles))*3*2*4*2
                if (not stats["valid"] or stats["notes"]!=n or stats["bytes"]!=actual or
                    stats["candidates"]!=expected_candidates or actual>fixed):
                    raise RuntimeError("native sweep count, extent or baseline dominance mismatch")
                verified(native,expected)
                export=folder/"native-export.json"
                run(editor,"--max-notes",n,native,"export-json",export)
                if digest(export)!=digest(src):
                    raise RuntimeError("native optimized archive differs from source")
                export.unlink()
                native_hash=digest(native)
                # Compare the real research envelopes with the native winner.
                # A smaller envelope is still research-only, not a supported
                # GHX replacement. Hypothetical costs are reported separately.
                envelope=min(row["best_research_envelope_bytes"] for row in case_rows)
                hypothetical=min(row["best_hypothetical_bytes"] for row in case_rows)
                summary={"case":case,"notes":n,"grid":grid,"optimizer":stats,
                         "seconds":elapsed,"native_bytes":actual,
                         "native_bits_per_note":8*actual/n,"native_sha256":native_hash,
                         "record_sha256":expected,"best_fixed_bytes":fixed,
                         "native_saving_vs_fixed_bytes":fixed-actual,
                         "best_research_envelope_bytes":envelope,
                         "best_hypothetical_bytes":hypothetical,
                         "envelope_saving_vs_native_bytes":actual-envelope,
                         "hypothetical_saving_vs_native_bytes":actual-hypothetical,
                         "production_candidate":False}
                report["native_sweeps"].append(summary)
                print(json.dumps({"native_sweep":summary}),flush=True)
                (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
        report["status"]="passed"
    except Exception as exc:
        report["error"]=str(exc)
        raise
    finally:
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
if __name__=="__main__":
    main()
