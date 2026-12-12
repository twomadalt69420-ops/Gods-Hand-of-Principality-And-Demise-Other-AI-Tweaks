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
        # Small four-tile fixture: independent physical edge construction,
        # exhaustive enumeration of all 2^3 partitions, then exact wrapper
        # comparison against the native dynamic-programming result.
        folder=root/"exact";folder.mkdir()
        n=4096;tile=1024;ids=[2*(i//tile)+(i%2) for i in range(n)]
        notes=[b"[%d,1,0]"%i for i in ids]
        def make_source(name,records,profile):
            src=folder/(name+".json");archive=folder/(name+".ghx")
            src.write_bytes(b'{"song":{"notes":[{"sectionNotes":['+b",".join(records)+b']}]}}')
            run(editor,"--max-notes",len(records),src,"import-json",archive,"--profile",profile,
                "--block-size",8388608,"--page-rows",16,"--compact-blocks",timeout=900)
            return archive
        source=make_source("source",notes,"fast")
        absolute=make_source("absolute",notes,"absolute")
        source_hash=digest(source)
        expected=hashlib.sha256(b"".join(struct.pack("<II",0,len(note))+note for note in notes)).hexdigest()
        costs={}
        for i in range(4):
            for j in range(i+1,5):
                edge=make_source(f"edge-{i}-{j}",notes[i*tile:j*tile],"absolute")
                wrapper=folder/f"edge-{i}-{j}.ghxo"
                call("--embed-v2",edge,wrapper,256,256,(j-i)*tile,"minimum")
                with v2.View(wrapper,(j-i)*tile) as view:
                    if view.blocks!=1:raise RuntimeError("exact oracle edge must be one block")
                    tag,count,size,sha,wire=view.reader.block_payload(0)
                    def varbytes(v):
                        n=1
                        while v>=128:n+=1;v>>=7
                        return n
                    costs[i,j]=33+varbytes(count)+varbytes(size)+len(wire)
        alternatives=[]
        for mask in range(8):
            cuts=[0]+[i for i in range(1,4) if mask&(1<<(i-1))]+[4]
            alternatives.append((sum(costs[i,j] for i,j in zip(cuts,cuts[1:])),len(cuts)-1,cuts))
        best=min(alternatives)
        exact=folder/"exact.ghx"
        fields=call("--repartition-exact",source,exact,8388608,tile,n,256)[0].split()
        counts,sha=physical(exact,n)
        if sha!=expected or fields[6]!=expected or int(fields[7])!=10 or int(fields[8])!=best[0] or len(counts)!=best[1]:
            raise RuntimeError(f"exact dynamic programming oracle {fields} {best}")
        proxy=folder/"proxy.ghx"
        call("--repartition-source",source,proxy,8388608,tile,n)
        winner=folder/"winner.ghxo";reference=folder/"reference.ghxo";matched=folder/"absolute.ghxo"
        call("--optimize-v2",matched,256,256,"minimum",n,absolute)
        result=call("--optimize-exact-adaptive-v2",source,winner,8388608,tile,256,256,"minimum",n)
        ref=call("--optimize-v2",reference,256,256,"minimum",n,source,proxy,exact)
        if digest(winner)!=digest(reference) or result[1].split()[4]!=ref[-1].split()[9]:
            raise RuntimeError("exact full-file winner")
        with v2.View(winner,n) as view:
            if view.record_hash.hex()!=expected or any(view.record_at(i)!=(0,notes[i]) for i in range(n)):
                raise RuntimeError("exact partition full inverse")
        if digest(source)!=source_hash:raise RuntimeError("exact source changed")
        row=dict(case="exact_exhaustive",notes=n,edges=len(costs),partitions=len(alternatives),
                 optimal_frame_bytes=best[0],selected_block_counts=counts,
                 matched_absolute_bytes=matched.stat().st_size,winner_bytes=winner.stat().st_size,
                 record_sha256=expected)
        report["rows"].append(row);print(json.dumps(row),flush=True)
        # A separate small window makes all 16 quarter tiles available
        # to an exhaustive fine-grid oracle. The refined grid is a subset.
        folder=root/"refined";folder.mkdir()
        n=1024;tile=256
        ids=[i%2 if i<448 else (rng.randrange(17)+2) for i in range(n)]
        notes=[b"[%d,1,0]"%i for i in ids]
        source=make_source("source",notes,"fast");before=digest(source)
        expected=hashlib.sha256(b"".join(struct.pack("<II",0,len(note))+note for note in notes)).hexdigest()
        coarse=folder/"coarse.ghx";fine=folder/"fine.ghx";refined=folder/"refined.ghx"
        coarse_fields=call("--repartition-exact",source,coarse,8388608,tile,n,256)[0].split()
        fine_fields=call("--repartition-exact",source,fine,8388608,tile//4,n,256)[0].split()
        fields=call("--repartition-refined",source,refined,8388608,tile,n,256)[0].split()
        edges,frame,coarse_frame,hits,windows=map(int,fields[7:])
        if not int(fine_fields[8])<=frame<=coarse_frame==int(coarse_fields[8]):
            raise RuntimeError("refined grid cost bounds")
        if not (10<edges<=136 and hits==10 and windows==1 and int(fine_fields[7])==136):
            raise RuntimeError("refinement edge reuse accounting")
        if physical(refined,n)[1]!=expected or fields[6]!=expected:raise RuntimeError("refined exact identity")
        paired_coarse=folder/"paired-coarse.ghx";paired_refined=folder/"paired-refined.ghx"
        joint_start=time.perf_counter()
        paired=call("--repartition-pair",source,paired_coarse,paired_refined,8388608,tile,n,256)
        joint_seconds=time.perf_counter()-joint_start
        if paired[0].split()[:9]!=coarse_fields or paired[1].split()!=fields:
            raise RuntimeError("paired report differs")
        if digest(paired_coarse)!=digest(coarse) or digest(paired_refined)!=digest(refined):
            raise RuntimeError("paired seed byte parity")
        call("--repartition-pair",source,paired_coarse,paired_refined,8388608,tile,n,256,ok=False)
        rejected_a=folder/"reject-pair-a";rejected_b=folder/"reject-pair-b"
        call("--repartition-pair",source,rejected_a,rejected_b,8388608,tile,n-1,256,ok=False)
        if rejected_a.exists() or rejected_b.exists():raise RuntimeError("paired publication failure")
        proxy=folder/"proxy.ghx";call("--repartition-source",source,proxy,8388608,tile,n)
        winner=folder/"winner.ghxo";reference=folder/"reference.ghxo"
        call("--optimize-refined-adaptive-v2",source,winner,8388608,tile,256,256,"minimum",n)
        call("--optimize-v2",reference,256,256,"minimum",n,source,proxy,coarse,refined)
        if digest(winner)!=digest(reference):raise RuntimeError("refined full-file winner")
        with v2.View(winner,n) as view:
            if view.record_hash.hex()!=expected or any(view.record_at(i)!=(0,notes[i]) for i in range(n)):
                raise RuntimeError("refined full inverse")
        rejected=folder/"rejected.ghx"
        call("--repartition-refined",source,rejected,8388608,255,n,256,ok=False)
        if rejected.exists() or digest(source)!=before:raise RuntimeError("refined publication")
        row=dict(case="refined_grid",notes=n,coarse_frame_bytes=coarse_frame,refined_frame_bytes=frame,
                 exhaustive_fine_frame_bytes=int(fine_fields[8]),unique_edge_encodes=edges,
                 reused_edges=hits,exhaustive_fine_edges=136,winner_bytes=winner.stat().st_size,
                 joint_seconds=joint_seconds,paired_edge_encodes=edges,independent_edge_encodes=edges+int(coarse_fields[7]),
                 record_sha256=expected)
        report["rows"].append(row);print(json.dumps(row),flush=True)
        report["status"]="passed"
    except Exception as exc:
        report["error"]=str(exc);raise
    finally:
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
if __name__=="__main__":main()
