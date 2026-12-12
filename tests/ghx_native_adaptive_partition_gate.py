#!/usr/bin/env python3
"""Compare entropy-proposed partition against the complete fixed-source grid."""
import argparse
import hashlib
import json
from pathlib import Path
import random
import struct
import subprocess
import sys
import time
from ghx_research_gate import digest,run

def main():
    p=argparse.ArgumentParser()
    p.add_argument("--engine",required=True,type=Path)
    p.add_argument("--upstream",required=True,type=Path)
    p.add_argument("--out",required=True,type=Path)
    a=p.parse_args()
    sys.path.insert(0,str(a.upstream.resolve()))
    import ghx_paged as paged
    import integrated_entropy_ordinal_research as v2
    root=a.out.resolve();root.mkdir(parents=True)
    editor=a.engine.resolve()/"ghx-edit";binary=a.engine.resolve()/"ghx-embedded-ordinal-research-test"
    report={"status":"incomplete","rows":[]}
    def call(*args,ok=True,query=""):
        r=subprocess.run([str(binary),*map(str,args)],input=query,text=True,capture_output=True,timeout=900)
        if r.returncode!=(0 if ok else 1):raise RuntimeError(f"native result {r.returncode}: {r.stderr[-2000:]}")
        return r.stdout.splitlines()
    def physical(path,n):
        with paged.PagedReader(path) as reader:
            h=hashlib.sha256();counts=[]
            for j in range(reader.block_count):
                tag,count,size,sha,wire=reader.block_payload(j)
                raw=reader.decode_payload(tag,wire,size)
                if hashlib.sha256(raw).digest()!=sha:raise RuntimeError("block digest")
                h.update(raw);counts.append(count)
            if sum(counts)!=n:raise RuntimeError("partition count")
            return counts,h.hexdigest()
    try:
        n=16384
        rng=random.Random(92173)
        cases={
            "phase_change":[2*(i//4096)+(i%2) for i in range(n)],
            "stationary":[i%2 for i in range(n)],
            "mixed":[i%2 if i<n//2 else rng.randrange(1024)+2 for i in range(n)],
            "unique":list(range(n))
        }
        for case,ids in cases.items():
            folder=root/case;folder.mkdir()
            notes=[b"[%d,1,0]"%i for i in ids]
            raw=b"".join(struct.pack("<II",0,len(note))+note for note in notes)
            expected=hashlib.sha256(raw).hexdigest()
            src=folder/"source.json";src.write_bytes(b'{"song":{"notes":[{"sectionNotes":['+b",".join(notes)+b']}]}}')
            archive=folder/"source.ghx"
            target=1024 if case=="stationary" else 8388608
            run(editor,"--max-notes",n,src,"import-json",archive,"--profile","fast","--block-size",target,"--page-rows",16,"--compact-blocks",timeout=900)
            source_hash=digest(archive)
            partition=folder/"adaptive.ghx"
            start=time.perf_counter()
            result=call("--repartition-source",archive,partition,8388608,1024,n)[0].split()
            partition_seconds=time.perf_counter()-start
            count,source_blocks,blocks,windows,split,bytes_=map(int,result[:6])
            counts,actual=physical(partition,n)
            if count!=n or actual!=expected or result[6]!=expected or blocks!=len(counts) or bytes_!=partition.stat().st_size:
                raise RuntimeError("partition identity")
            if case=="phase_change" and (split!=1 or counts!=[4096]*4):raise RuntimeError(f"phase partition {counts}")
            if case=="stationary" and (blocks!=1 or source_blocks<=blocks):raise RuntimeError("stationary merge")
            if case=="unique" and blocks!=1:raise RuntimeError("unique raw proxy should not split")
            fixed=folder/"fixed.ghxo";adaptive=folder/"winner.ghxo"
            fixed_rows=call("--optimize-v2",fixed,256,256,"minimum",n,archive)
            start=time.perf_counter()
            adaptive_rows=call("--optimize-adaptive-v2",archive,adaptive,8388608,1024,256,256,"minimum",n)
            elapsed=time.perf_counter()-start
            reference=folder/"reference.ghxo"
            reference_rows=call("--optimize-v2",reference,256,256,"minimum",n,archive,partition)
            winner=adaptive_rows[1].split()
            ref=reference_rows[-1].split()
            if winner[:4]!=ref[1:5] or winner[4:6]!=ref[9:11] or int(winner[6])!=len(reference_rows)-1:
                raise RuntimeError("adaptive exact grid selection")
            if digest(adaptive)!=digest(reference) or adaptive.stat().st_size>fixed.stat().st_size:
                raise RuntimeError("adaptive winner differs or regresses")
            ordinals=[0,n-1,*range(0,n,1024)]+[rng.randrange(n) for _ in range(50)]
            with v2.View(adaptive,n) as view:
                if view.record_hash.hex()!=expected or any(view.record_at(i)!=(0,notes[i]) for i in ordinals):
                    raise RuntimeError("adaptive exact inverse")
            lines=call(adaptive,n,query=" ".join(map(str,ordinals)))
            if lines[0]!=f"2 {n} {expected}":raise RuntimeError("native adaptive identity")
            for i,line in zip(ordinals,lines[1:]):
                if bytes.fromhex(line.split()[-1])!=notes[i]:raise RuntimeError("native adaptive ordinal")
            call("--repartition-source",archive,partition,8388608,1024,n,ok=False)
            rejected=folder/"reject.ghx"
            call("--repartition-source",archive,rejected,8388608,1024,n-1,ok=False)
            call("--repartition-source",archive,rejected,0,1024,n,ok=False)
            if rejected.exists() or digest(archive)!=source_hash or physical(partition,n)[1]!=expected:
                raise RuntimeError("partition publication/source identity")
            row=dict(case=case,notes=n,source_blocks=source_blocks,partition_blocks=blocks,
                     partition_counts=counts,windows=windows,split_windows=split,
                     partition_seconds=partition_seconds,optimizer_seconds=elapsed,
                     fixed_bytes=fixed.stat().st_size,adaptive_bytes=adaptive.stat().st_size,
                     selected_source=int(winner[0]),record_sha256=expected)
            report["rows"].append(row);print(json.dumps(row),flush=True)
        report["status"]="passed"
    except Exception as exc:
        report["error"]=str(exc);raise
    finally:
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
if __name__=="__main__":main()
