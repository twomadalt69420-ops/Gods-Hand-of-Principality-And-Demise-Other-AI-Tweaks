#!/usr/bin/env python3
"""Independent full-file search oracle: re-create every physical candidate."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
import time
import struct
import random
from ghx_research_gate import digest,run
from ghx_integrated_ordinal_gate import fixture

def main():
    p=argparse.ArgumentParser()
    p.add_argument("--engine",required=True,type=Path)
    p.add_argument("--upstream",required=True,type=Path)
    p.add_argument("--out",required=True,type=Path)
    a=p.parse_args()
    sys.path.insert(0,str(a.upstream.resolve()))
    import integrated_entropy_ordinal_research as v2
    root=a.out.resolve();root.mkdir(parents=True)
    editor=a.engine.resolve()/"ghx-edit";binary=a.engine.resolve()/"ghx-embedded-ordinal-research-test"
    report={"status":"incomplete","rows":[]}
    def cli(*args,ok=True,with_stats=False):
        r=subprocess.run([str(binary),*map(str,args)],capture_output=True,text=True,timeout=1200)
        if r.returncode!=(0 if ok else 1):raise RuntimeError(f"native result {r.returncode}: {r.stderr[-1000:]}")
        lines=r.stdout.strip().splitlines()
        if with_stats:
            tag,prefixes,indices,reused,avoided,selections,repage,frames,model_passes,model_blocks,model_reuses,proof_reuses,avoided_visits,repage_proofs,repage_visits=r.stderr.strip().split()
            if tag!="OPT":raise RuntimeError("missing optimization counters")
            return lines,dict(prefix_builds=int(prefixes),global_index_builds=int(indices),
                              reused_prefixes=int(reused),avoided_prefix_bytes=int(avoided),
                              entropy_selection_passes=int(selections),repage_passes=int(repage),reused_frames=int(frames),
                              model_generation_passes=int(model_passes),model_block_generations=int(model_blocks),model_block_reuses=int(model_reuses),
                              verified_prefix_reuses=int(proof_reuses),avoided_record_visits=int(avoided_visits),
                              verified_repage_reuses=int(repage_proofs),avoided_repage_record_visits=int(repage_visits))
        return lines
    def parse(line):
        kind,source,page,g,l,n,b,prefix,index,total,sha,indexed=line.split()
        return dict(kind=kind,source=int(source),page=int(page),global_stride=int(g),local_stride=int(l),
                    notes=int(n),blocks=int(b),prefix=int(prefix),index=int(index),total=int(total),
                    sha=sha,indexed=int(indexed))
    try:
        # Exercise all models, including empty/single/multiple checkpoint
        # tables, all strides and nonconsecutive stride subsets.
        report["checkpoint_batches"]=[]
        rng=random.Random(92173)
        raw_file=root/"checkpoint.raw"
        for k in (1,2,3,17,256,257):
            for n in (257,4096,9001):
                ids=list(range(k))+[rng.randrange(k) for _ in range(n-k)]
                records=[(i%7,("[0,%d,0]"%i).encode()) for i in ids]
                raw_file.write_bytes(b"".join(struct.pack("<II",sec,len(note))+note for sec,note in records))
                binary_count,multi_count,comparisons=map(int,cli("--check-checkpoint-batch",raw_file)[0].split())
                expected=(4,0,64) if k==2 else (0,4,32) if 3<=k<=256 else (0,0,0)
                if (binary_count,multi_count,comparisons)!=expected:raise RuntimeError("batch model coverage")
                report["checkpoint_batches"].append(dict(alphabet=k,notes=n,comparisons=comparisons))
        raw_file.unlink()
        n=4096
        for case in ("ternary","mixed","unique"):
            folder=root/case;folder.mkdir()
            src=folder/"src.json";records,expected=fixture(src,n,case)
            sources=[]
            for target in (1024,16384):
                path=folder/f"{target}.ghx"
                run(editor,"--max-notes",n,src,"import-json",path,"--profile","fast","--block-size",target,"--page-rows",16,"--compact-blocks")
                sources.append(path)
            hashes=[digest(s) for s in sources]
            for mode in ("minimum","force"):
                dest=folder/"winner.ghxo"
                start=time.perf_counter()
                lines,stats=cli("--optimize-v2",dest,1024,1024,mode,n,*sources,with_stats=True)
                rows=[parse(s) for s in lines]
                elapsed=time.perf_counter()-start
                candidates,winner=rows[:-1],rows[-1]
                if len(candidates)!=16 or winner["kind"]!="winner" or any(c["kind"]!="candidate" for c in candidates):
                    raise RuntimeError("search coverage")
                keys={(c["source"],c["page"],c["global_stride"],c["local_stride"]) for c in candidates}
                if keys!={(i,p,g,l) for i in range(2) for p in (16,64) for g in (256,1024) for l in (256,1024)}:
                    raise RuntimeError("search grid differs")
                order=lambda c:(c["source"],c["page"],c["global_stride"],c["local_stride"])
                if candidates!=sorted(candidates,key=order):raise RuntimeError("candidate order changed")
                expected_avoided=sum(c["prefix"] for c in candidates if c["global_stride"]!=256)
                expected_frames=sum(c["blocks"] for c in candidates if c["page"]==64 and c["global_stride"]==256)
                expected_models=sum(c['blocks'] for c in candidates if c['page']==16 and c['global_stride']==256 and c['local_stride']==256)
                if stats!=dict(prefix_builds=8,global_index_builds=16,reused_prefixes=8,avoided_prefix_bytes=expected_avoided,
                               entropy_selection_passes=4,repage_passes=4,reused_frames=expected_frames,
                               model_generation_passes=2,model_block_generations=expected_models,model_block_reuses=expected_models,
                               verified_prefix_reuses=8,avoided_record_visits=8*n,verified_repage_reuses=4,avoided_repage_record_visits=8*n):
                    raise RuntimeError("prefix reuse counters")
                best=min(candidates,key=lambda c:c["total"])
                if dict(winner,kind="candidate")!=best:raise RuntimeError("minimum or tie rule")
                if dest.stat().st_size!=winner["total"]:raise RuntimeError("winner extent")
                oracle_start=time.perf_counter()
                for c in candidates:
                    trial=folder/"oracle.ghxo"
                    line=cli("--embed-v2",sources[c["source"]],trial,c["global_stride"],c["local_stride"],n,mode,c["page"])[0].split()
                    notes,blocks,prefix,index,total=map(int,line[:5])
                    if (notes,blocks,prefix,index,total,line[5],int(line[7]))!=(c["notes"],c["blocks"],c["prefix"],c["index"],c["total"],c["sha"],c["indexed"]):
                        raise RuntimeError("candidate accounting oracle")
                    if total!=trial.stat().st_size or total!=prefix+index+24 or line[5]!=expected:
                        raise RuntimeError("physical candidate identity")
                    if c==best and trial.read_bytes()!=dest.read_bytes():raise RuntimeError("winner bytes differ")
                    trial.unlink()
                oracle_seconds=time.perf_counter()-oracle_start
                with v2.View(dest,n) as view:
                    for i in (0,255,256,n//2,n-1):
                        if view.record_at(i)!=records[i]:raise RuntimeError("winner inverse")
                before=digest(dest);cli("--optimize-v2",dest,256,256,mode,n,*sources,ok=False)
                if digest(dest)!=before or [digest(s) for s in sources]!=hashes:raise RuntimeError("source or destination mutated")
                row=dict(case=case,mode=mode,elapsed_seconds=elapsed,independent_seconds=oracle_seconds,winner=winner,candidates=candidates,reuse=stats)
                report["rows"].append(row);print(json.dumps(row),flush=True);dest.unlink()
            # Same note count and skeleton, differing explicit records.
            changed=folder/"changed.json";data=src.read_bytes()
            changed.write_bytes(data.replace(b"[0,0,0]",b"[0,3,0]",1) if case=="ternary" else data.replace(b"[0,1,0]",b"[0,3,0]",1))
            if changed.read_bytes()!=data:
                wrong=folder/"changed.ghx"
                run(editor,"--max-notes",n,changed,"import-json",wrong,"--profile","fast","--block-size",1024,"--page-rows",16,"--compact-blocks")
                cli("--optimize-v2",folder/"rejected.ghxo",256,256,"minimum",n,sources[0],wrong,ok=False)
                if (folder/"rejected.ghxo").exists():raise RuntimeError("mismatched source published")
        report["status"]="passed"
    except Exception as exc:
        report["error"]=str(exc);raise
    finally:
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
if __name__=="__main__":main()
