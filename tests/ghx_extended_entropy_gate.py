#!/usr/bin/env python3
"""Measure new research codecs on complete native-source GHXO files.

Native writer supports tags 43..53. Python constructs exact research frames;
native reader must independently authenticate 46..53.
"""
import argparse
import hashlib
import json
from pathlib import Path
import random
import struct
import subprocess
import sys
import tempfile
from ghx_research_gate import digest,run

def main():
    p=argparse.ArgumentParser()
    p.add_argument("--engine",required=True,type=Path)
    p.add_argument("--upstream",required=True,type=Path)
    p.add_argument("--out",required=True,type=Path)
    a=p.parse_args()
    sys.path.insert(0,str(a.upstream.resolve()))
    import ghx
    import ghx_paged as paged
    import ordinal_index_research as old
    import compressed_ordinal_index_research as compressed
    import integrated_entropy_ordinal_research as v2
    import indexed_multisymbol_entropy_research as multi
    import compact_frequency_entropy_research as frequency
    import compact_dictionary_entropy_research as dictionary
    import higher_order_entropy_research as higher
    import wide_entropy_research as wide
    import compact_wide_index_research as wide_index
    import wide_context_entropy_research as sparse
    import compact_context_models_research as compact_context
    import small_sparse_entropy_research as small_sparse
    from higher_order_entropy_benchmark import debruijn
    root=a.out.resolve();root.mkdir(parents=True)
    editor=a.engine.resolve()/"ghx-edit";binary=a.engine.resolve()/"ghx-embedded-ordinal-research-test"
    report={"status":"incomplete","upstream":"7a437291d73b2ff84cb0149d7657ef60e1ccca30","rows":[]}
    def cli(*args,query="",ok=True):
        r=subprocess.run([str(binary),*map(str,args)],input=query,text=True,capture_output=True,timeout=300)
        if r.returncode!=(0 if ok else 1):raise RuntimeError(f"native result {r.returncode}: {r.stderr[-1000:]}")
        return r.stdout.splitlines()
    def physical(dest,chart,page_rows,raw,tag,wire,n,stride,expected):
        prefix=dest.with_suffix(".prefix")
        with prefix.open("wb") as out,tempfile.TemporaryFile() as pages,tempfile.TemporaryFile() as entries:
            spool=paged.PageSpool(pages,entries,page_rows,False,True)
            out.write(ghx.HEADER.pack(b"GHX1",4))
            spool.append(out.tell(),None)
            paged.write_block(out,tag,n,len(raw),hashlib.sha256(raw).digest(),wire,True)
            spool.finish(out,chart,n)
        size=prefix.stat().st_size
        with paged.PagedReader(prefix) as reader,tempfile.TemporaryFile() as index:
            index.write(compressed.HEADER.pack(compressed.MAGIC,stride,n,reader.block_count,size,
                                              old.fingerprint(reader.file),bytes.fromhex(expected)))
            count,_=compressed.write_pages(index,old.points(reader,stride))
            if count!=(n+stride-1)//stride:raise RuntimeError("global index count")
            index_size=index.tell()
            index.seek(0)
            with dest.open("wb") as out:
                out.write(prefix.read_bytes());out.write(index.read())
                out.write(v2.TRAILER.pack(b"GHXO",2,size,index_size))
        prefix.unlink()
        if dest.stat().st_size!=size+index_size+24:raise RuntimeError("physical accounting")
        return size,index_size
    try:
        n=12000
        rng=random.Random(92173)
        cycle=debruijn(2)
        cases={
            "ternary":[i%3 for i in range(n)],
            "order2":[cycle[i%len(cycle)] for i in range(n)],
            "shared_prefix":[i%17 for i in range(n)],
            "wide_uniform":list(range(1024))+[rng.randrange(1024) for _ in range(n-1024)],
            "wide_context":list(range(1024))+[(i*4+(i//64)%4)%1024 for i in range(n-1024)],
            "wide_skewed":list(range(4096))+[0 if rng.randrange(10) else rng.randrange(4096) for _ in range(n-4096)]
        }
        seen=set();report['metadata_comparisons']=0;report['higher_comparisons']=0;report['wide_comparisons']=0;report['sparse_comparisons']=0;report['compact_sparse_comparisons']=0;report['small_sparse_comparisons']=0;report['native_writer_rows']=[]
        v2.TAGS[51]=sparse
        def check_wide(raw,folder):
            raw_file=folder/"wide-raw";candidate_file=folder/"wide-candidates"
            raw_file.write_bytes(raw);cli("--wide-candidates",raw_file,candidate_file)
            data=candidate_file.read_bytes();pos=0;actual=[]
            while pos<len(data):
                if len(data)-pos<5:raise RuntimeError("wide result framing")
                tag,length=struct.unpack_from("<BI",data,pos);pos+=5
                if tag not in (49,50) or not 0<length<=len(data)-pos:raise RuntimeError("wide result extent")
                actual.append((tag,data[pos:pos+length]));pos+=length
            reference=[]
            for w,_ in wide.candidates(raw):
                reference.extend(((49,w),(50,wide_index.compact(w,len(raw))[0])))
            if sorted(actual)!=sorted(reference):raise RuntimeError("native wide candidate byte parity")
            report["wide_comparisons"]+=len(reference)
            raw_file.unlink();candidate_file.unlink()
            raw_file.write_bytes(raw);cli("--sparse-candidates",raw_file,candidate_file)
            data=candidate_file.read_bytes();pos=0;actual=[]
            while pos<len(data):
                if len(data)-pos<4:raise RuntimeError("sparse result framing")
                length=struct.unpack_from("<I",data,pos)[0];pos+=4
                if not 0<length<=len(data)-pos:raise RuntimeError("sparse result extent")
                actual.append(data[pos:pos+length]);pos+=length
            reference=[w for w,_ in sparse.candidates(raw)]
            if sorted(actual)!=sorted(reference):raise RuntimeError("native sparse candidate byte parity")
            report["sparse_comparisons"]+=len(reference)
            cli("--compact-sparse-candidates",raw_file,candidate_file)
            data=candidate_file.read_bytes();pos=0;actual=[]
            while pos<len(data):
                if len(data)-pos<4:raise RuntimeError("compact sparse result framing")
                length=struct.unpack_from("<I",data,pos)[0];pos+=4
                if not 0<length<=len(data)-pos:raise RuntimeError("compact sparse result extent")
                actual.append(data[pos:pos+length]);pos+=length
            compact_reference=[]
            for w in reference:
                item=compact_context.compact(w,len(raw))
                if item is not None:compact_reference.append(item[0])
            if sorted(actual)!=sorted(compact_reference):raise RuntimeError("native compact sparse byte parity")
            report["compact_sparse_comparisons"]+=len(compact_reference)
            cli("--small-sparse-candidates",raw_file,candidate_file)
            data=candidate_file.read_bytes();pos=0;actual=[]
            while pos<len(data):
                if len(data)-pos<4:raise RuntimeError("small sparse result framing")
                length=struct.unpack_from("<I",data,pos)[0];pos+=4
                if not 0<length<=len(data)-pos:raise RuntimeError("small sparse result extent")
                actual.append(data[pos:pos+length]);pos+=length
            reference=[w for w,_ in small_sparse.candidates(raw)]
            if sorted(actual)!=sorted(reference):raise RuntimeError("native small sparse byte parity")
            report["small_sparse_comparisons"]+=len(reference)
            raw_file.unlink();candidate_file.unlink()
        # Boundary and model-mode coverage independent of the archive fixtures.
        for k in (1,2,3,17,256,257,4096,4097):
            notes=[b"[%d,1,0]"%i for i in range(k)]
            for copies in (1,2):
                raw=b"".join(struct.pack("<II",0,len(note))+note for _ in range(copies) for note in notes)
                check_wide(raw,root)
        for case,ids in cases.items():
            folder=root/case;folder.mkdir()
            notes=[b'[0,1,0,"common metadata '+str(i).encode()+b'"]' for i in ids]
            raw=b"".join(struct.pack("<II",0,len(note))+note for note in notes)
            expected=hashlib.sha256(raw).hexdigest()
            src=folder/"source.json";src.write_bytes(b'{"song":{"notes":[{"sectionNotes":['+b",".join(notes)+b']}]}}')
            archive=folder/"source.ghx"
            run(editor,"--max-notes",n,src,"import-json",archive,"--profile","absolute","--block-size",8388608,"--page-rows",16,"--compact-blocks",timeout=900)
            before=digest(archive)
            with paged.PagedReader(archive) as reader:
                if reader.block_count!=1:raise RuntimeError("expected single physical block")
                tag,count,size,sha,payload=reader.block_payload(0)
                if count!=n or reader.decode_payload(tag,payload,size)!=raw:raise RuntimeError("native source identity")
                chart=reader.root_chart;page_rows=reader.page_rows
            ordinals=[0,n-1,255,256,1023,1024,4095,4096]+[rng.randrange(n) for _ in range(128)]
            query=" ".join(map(str,ordinals))+"\n"
            raw_file=folder/"higher-raw";candidate_file=folder/"higher-candidates"
            raw_file.write_bytes(raw);cli("--higher-candidates",raw_file,candidate_file)
            data=candidate_file.read_bytes();pos=0;actual=[]
            while pos<len(data):
                if len(data)-pos<4:raise RuntimeError("higher result framing")
                length=struct.unpack_from("<I",data,pos)[0];pos+=4
                if not 0<length<=len(data)-pos:raise RuntimeError("higher result extent")
                actual.append(data[pos:pos+length]);pos+=length
            reference=[w for w,_ in higher.candidates(raw)]
            if sorted(actual)!=sorted(reference):raise RuntimeError("native higher candidate byte parity")
            report["higher_comparisons"]+=len(reference)
            raw_file.unlink();candidate_file.unlink()
            check_wide(raw,folder)
            for stride in (256,4096):
                baseline=folder/"baseline.ghxo"
                result=cli("--embed-v2",archive,baseline,stride,stride,n,"minimum")[0].split()
                base_bytes=int(result[4])
                if result[5]!=expected or base_bytes!=baseline.stat().st_size:raise RuntimeError("native baseline identity")
                with v2.View(baseline,n) as view:
                    if view.record_hash.hex()!=expected or any(view.record_at(i)!=(0,notes[i]) for i in ordinals):raise RuntimeError('native writer inverse')
                baseline.unlink()
                choices={}
                def offer(tag,wire):
                    if wire is None:return
                    if tag not in choices or (len(wire),wire)<(len(choices[tag]),choices[tag]):choices[tag]=wire
                for w,_ in multi.candidates(raw,(stride,)):
                    offer(45,w)
                    f=frequency.compact(w,len(raw))
                    d=dictionary.compact(f[0],len(raw)) if f is not None else None
                    if f is not None:offer(46,f[0])
                    if d is not None:offer(47,d[0])
                    raw_file=folder/"raw";wire_file=folder/"tag45";f_file=folder/"tag46";d_file=folder/"tag47"
                    raw_file.write_bytes(raw);wire_file.write_bytes(w)
                    cli("--compact-metadata",raw_file,wire_file,f_file,d_file)
                    if f_file.read_bytes()!=(f[0] if f is not None else b"") or d_file.read_bytes()!=(d[0] if d is not None else b""):
                        raise RuntimeError("native metadata byte parity")
                    report["metadata_comparisons"]+=2
                    for path in (raw_file,wire_file,f_file,d_file):path.unlink()
                for w,_ in higher.candidates(raw,(stride,)):offer(48,w)
                for w,_ in wide.candidates(raw,(stride,)):
                    offer(49,w);offer(50,wide_index.compact(w,len(raw))[0])
                for w,_ in sparse.candidates(raw,(stride,)):
                    offer(51,w)
                    item=compact_context.compact(w,len(raw))
                    if item is not None:offer(52,item[0])
                for w,_ in small_sparse.candidates(raw,(stride,)):offer(53,w)
                if 45 in choices or 49 in choices:
                    forced=folder/"forced.ghxo"
                    result=cli("--embed-v2",archive,forced,stride,stride,n,"force")[0].split()
                    with v2.View(forced,n) as view:
                        tag,count,size,sha,wire=view.reader.block_payload(0)
                        best=min(len(w) for t,w in choices.items() if 45<=t<=53)
                        if tag not in (45,46,47,48,49,50,51,52,53) or len(wire)!=best or view.record_hash.hex()!=expected:
                            raise RuntimeError("native entropy selector minimum")
                        if any(view.record_at(i)!=(0,notes[i]) for i in ordinals):raise RuntimeError("native forced inverse")
                    report["native_writer_rows"].append(dict(case=case,stride=stride,tag=tag,bytes=forced.stat().st_size))
                    forced.unlink()
                for tag,wire in sorted(choices.items()):
                    dest=folder/"candidate.ghxo"
                    prefix,index=physical(dest,chart,page_rows,raw,tag,wire,n,stride,expected)
                    with v2.View(dest,n) as view:
                        if view.record_hash.hex()!=expected or any(view.record_at(i)!=(0,notes[i]) for i in ordinals):
                            raise RuntimeError("Python exact inverse")
                    if tag<=53:
                        fast=cli(dest,n,query=query)
                        slow=cli(dest,n,0,query=query)
                        if fast!=slow or fast[0]!=f"2 {n} {expected}" or len(fast)!=len(ordinals)+1:
                            raise RuntimeError("native authentication parity")
                        for ordinal,line in zip(ordinals,fast[1:]):
                            block,first,count,headers,section,note=line.split()
                            if (int(block),int(first),int(count),int(section),bytes.fromhex(note))!=(0,0,n,0,notes[ordinal]):
                                raise RuntimeError("native exact ordinal")
                        cli(dest,n-1,ok=False);cli(dest,n,query=str(n),ok=False)
                        damaged=folder/"damaged.ghxo";data=dest.read_bytes()
                        damaged.write_bytes(data[:-1]);cli(damaged,n,ok=False);damaged.unlink()
                    else:cli(dest,n,ok=False)
                    row=dict(case=case,notes=n,distinct=len(set(ids)),stride=stride,tag=tag,
                             payload_bytes=len(wire),prefix_bytes=prefix,index_bytes=index,total_bytes=dest.stat().st_size,
                             bits_per_note=8*dest.stat().st_size/n,native_baseline_bytes=base_bytes,
                             saved_bytes=base_bytes-dest.stat().st_size,native_verified=tag<=53,
                             record_sha256=expected)
                    report["rows"].append(row);print(json.dumps(row),flush=True);seen.add(tag);dest.unlink()
            if digest(archive)!=before:raise RuntimeError("source changed")
            archive.unlink();src.unlink()
        if not set(range(45,54))<=seen:raise RuntimeError(f"incomplete tag coverage {seen}")
        report["status"]="passed"
    except Exception as exc:
        report["error"]=str(exc);raise
    finally:
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
if __name__=="__main__":main()
