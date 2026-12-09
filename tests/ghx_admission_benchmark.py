#!/usr/bin/env python3
"""Compare bounded parallel admission on identical archive bytes and settings."""
import argparse
import json
import os
from pathlib import Path
import platform
import statistics
import subprocess
from ghx_scale_benchmark import generate, digest, run
from ghx_optimizer_benchmark import generate_mixed

CONFIGS=((1,64),(2,16),(2,64),(4,64))
def identical(path,n):
    # A single section permits truly byte-identical physical windows.
    with path.open("wb",buffering=1<<20) as out:
        out.write(b'{"song":{"song":"identical","bpm":120,"keyCount":4,"notes":[{"mustHitSection":false,"sectionNotes":[')
        for i in range(n):
            if i:out.write(b",")
            out.write(b"[0,1,0]")
        out.write(b"]}]}}")

def benchmark(binary,root,n,pattern,block,repeats):
    root.mkdir(parents=True)
    source=root/"source.json";archive=root/"chart.ghx"
    report={"notes":n,"pattern":pattern,"block_size":block,"repeats":repeats,
            "platform":platform.platform(),"cpu_count":os.cpu_count(),"status":"incomplete","runs":[]}
    stages={}
    try:
        {"identical":identical,"dense":generate,"mixed":generate_mixed}[pattern](source,n)
        report["source_sha256"]=digest(source)
        base=[binary/"ghx-edit","--max-notes",n,source,"import-json"]
        flags=["--profile","balanced","--block-size",block,"--page-rows",16,"--section-rows",128,"--compact-blocks","--directory-groups",64,"--workers",2]
        run("cached_import",[*base,archive,*flags],root,stages)
        uncached=root/"uncached.ghx"
        run("uncached_import",[*base,uncached,*flags,"--no-block-cache"],root,stages)
        report["archive_sha256"]=digest(archive)
        assert digest(uncached)==report["archive_sha256"],"cache changed exact archive"
        uncached.unlink()
        report["archive_bytes"]=archive.stat().st_size
        exported=root/"export.json"
        subprocess.run([str(binary/"ghx-edit"),"--max-notes",str(n),str(archive),"export-json",str(exported)],check=True,capture_output=True)
        assert digest(exported)==report["source_sha256"],"source/export mismatch"
        exported.unlink();source.unlink()
        baseline=None
        for repeat in range(repeats):
            configs=CONFIGS[repeat%len(CONFIGS):]+CONFIGS[:repeat%len(CONFIGS)]
            for workers,mib in configs:
                label=f"{repeat}-{workers}-{mib}"
                r=run(label,[binary/"ghx-paged-play",archive,"--admission-only","--max-notes",n,
                    "--gameplay-index-bytes",0,"--disk-sections","--verify-ordinals","--verify-timeline",
                    "--verify-admission-digest","--validation-workers",workers,"--validation-buffer-mib",mib],root,stages)
                x=json.loads(r["stdout"])
                assert x["verified_notes"]==n and x["disk_backed"] and x["disk_sections"]
                assert x["validation_workers"]==workers and x["validation_buffer_bytes"]==mib<<20
                assert len(x["admission_sha256"])==64 and len(x["timeline_sha256"])==64
                assert x["verified_ordinals"]==sorted({0,n-1})
                key={k:x[k] for k in ("verified_notes","index_pages","sections","timeline_samples","timeline_sha256","admission_sha256","verified_ordinals")}
                if baseline is None:baseline=key
                assert key==baseline,"parallel admission digest/metadata mismatch"
                assert digest(archive)==report["archive_sha256"],"archive changed"
                report["runs"].append({"repeat":repeat,"workers":workers,"buffer_mib":mib,
                    "wall_seconds":r["seconds"],"peak_rss_kib":r["peak_rss_kib"],"index_seconds":x["index_seconds"],"admission":key})
                (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
        report["medians"]={}
        for w,m in CONFIGS:
            rows=[r for r in report["runs"] if r["workers"]==w and r["buffer_mib"]==m]
            report["medians"][f"{w}/{m}"]={k:statistics.median(r[k] for r in rows) for k in ("wall_seconds","index_seconds","peak_rss_kib")}
        base_seconds=report["medians"]["1/64"]["index_seconds"]
        report["index_speedup"]={k:base_seconds/v["index_seconds"] for k,v in report["medians"].items()}
        report["status"]="passed"
    except Exception as exc:
        report["error"]=str(exc)
        raise
    finally:
        report["stages"]=stages
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
    return report

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--bin",type=Path,required=True);p.add_argument("--out",type=Path,required=True)
    p.add_argument("--notes",type=int,default=1000000)
    p.add_argument("--repeats",type=int,default=3)
    p.add_argument("--patterns",nargs="+",choices=("identical","dense","mixed"),default=["identical","dense","mixed"])
    p.add_argument("--blocks",nargs="+",type=int,default=[65536,8388608])
    a=p.parse_args()
    if not 1<=a.notes<=10000000 or not 1<=a.repeats<=10 or any(not 1<=b<=8388608 for b in a.blocks):p.error("invalid benchmark budget")
    a.out.mkdir(parents=True,exist_ok=True)
    reports=[]
    for pattern in a.patterns:
        for block in a.blocks:
            reports.append(benchmark(a.bin.resolve(),a.out.resolve()/f"{pattern}-{block}",a.notes,pattern,block,a.repeats))
    (a.out/"summary.json").write_text(json.dumps(reports,indent=2)+"\n")
if __name__=="__main__":main()
