#!/usr/bin/env python3
"""Compare native GHXO v1/v2 lookup against Python and exact fixture records."""
import argparse
import hashlib
from pathlib import Path
import random
import os
import subprocess
import sys
import json
from ghx_research_gate import digest,run
from ghx_integrated_ordinal_gate import fixture

def main():
    p=argparse.ArgumentParser()
    p.add_argument("--engine",required=True,type=Path)
    p.add_argument("--upstream",required=True,type=Path)
    p.add_argument("--out",required=True,type=Path)
    a=p.parse_args()
    sys.path.insert(0,str(a.upstream.resolve()))
    import embedded_ordinal_index_research as v1
    import integrated_entropy_ordinal_research as v2
    import wide_context_entropy_research as sparse
    v2.TAGS[51]=sparse
    import ghx_paged as paged
    import struct
    root=a.out.resolve();root.mkdir(parents=True)
    editor=a.engine.resolve()/"ghx-edit";binary=a.engine.resolve()/"ghx-embedded-ordinal-research-test"
    report={"status":"incomplete","rows":[]}
    def call(path,n,queries=(),ok=True,auth=None):
        args=[str(binary),str(path),str(n)]
        if auth is not None:args.append(str(auth))
        result=subprocess.run(args,input=" ".join(map(str,queries)),text=True,capture_output=True,timeout=300)
        if result.returncode!=(0 if ok else 1):raise RuntimeError(f"native result {result.returncode}: {result.stderr[-1000:]}")
        if not ok:return result.stdout.splitlines()
        tag,enabled,allocated,fast,slow=result.stderr.strip().split()
        if tag!="AUTH":raise RuntimeError("missing auth counters")
        return result.stdout.splitlines(),dict(enabled=int(enabled),bytes=int(allocated),fast=int(fast),slow=int(slow))
    def writer(*args,ok=True):
        result=subprocess.run([str(binary),*map(str,args)],text=True,capture_output=True,timeout=300)
        if result.returncode!=(0 if ok else 1):raise RuntimeError(f"writer result {result.returncode}: {result.stderr[-1000:]}")
        return result.stdout.strip()
    try:
        n=4096
        for case in ("alternating","ternary","mixed","unique"):
            folder=root/case;folder.mkdir()
            src=folder/"source.json";records,expected=fixture(src,n,case)
            for layout in ("plain","grouped"):
                archive=folder/f"{layout}.ghx"
                args=["--profile","fast","--block-size",1024,"--page-rows",16,"--compact-blocks"]
                if layout=="grouped":args+=["--directory-groups",64]
                run(editor,"--max-notes",n,src,"import-json",archive,*args)
                before=digest(archive)
                # Eligibility is per physical block, not per entire chart.
                with paged.PagedReader(archive) as source_view:
                    eligible=[]
                    for j in range(source_view.block_count):
                        tag,count,size,checksum,payload=source_view.block_payload(j)
                        raw=source_view.decode_payload(tag,payload,size)
                        pos=0;keys=set()
                        for _ in range(count):
                            section,length=struct.unpack_from("<II",raw,pos)
                            keys.add((section,raw[pos+8:pos+8+length]));pos+=8+length
                        if pos!=len(raw):raise RuntimeError("source framing")
                        eligible.append((count,len(keys)))
                for stride in (256,1024,4096):
                    native=folder/"native.ghxo";reference=folder/"reference.ghxo";extracted=folder/"extracted.ghx"
                    python_report=v1.embed(archive,reference,stride,n)
                    result=writer("--embed-v1",archive,native,stride,n).split()
                    count,blocks,prefix,index,total=map(int,result[:5])
                    if count!=n or result[5]!=expected or total!=native.stat().st_size or total!=prefix+index+24 or prefix!=archive.stat().st_size:
                        raise RuntimeError("native writer accounting")
                    if native.read_bytes()[:prefix]!=archive.read_bytes():raise RuntimeError("native prefix differs")
                    with v1.View(native,n) as view,v1.View(reference,n) as oracle:
                        if view.blocks!=blocks or view.record_hash.hex()!=expected:raise RuntimeError("native writer identity")
                        for i in [0,n-1,*range(0,n,stride)]:
                            if view.locate(i)!=oracle.locate(i) or view.record_at(i)!=records[i]:
                                raise RuntimeError("native writer Python inverse")
                    writer("--extract-v1",native,extracted,n)
                    if extracted.read_bytes()!=archive.read_bytes():raise RuntimeError("native extraction differs")
                    native_hash=digest(native)
                    audit=writer("--audit-ghxo",native,n).splitlines()
                    fields=audit[0].split()
                    if fields[0]!="audit" or fields[-1]!=expected:raise RuntimeError("v1 audit identity")
                    an,ab,ar,ap,ah,am,ai,at,az,ix=map(int,fields[1:-1])
                    if (an,ab,ai,at,az,ix)!=(n,blocks,index,24,total,0) or ap+ah+am!=prefix:
                        raise RuntimeError("v1 audit accounting")
                    writer("--embed-v1",archive,native,stride,n,ok=False)
                    writer("--extract-v1",native,extracted,n,ok=False)
                    writer("--embed-v1",archive,folder/"rejected.ghxo",stride,n-1,ok=False)
                    if (folder/"rejected.ghxo").exists() or digest(native)!=native_hash or digest(extracted)!=before:
                        raise RuntimeError("native publication changed existing output")
                    report["rows"].append(dict(case=case,layout=layout,writer=True,stride=stride,
                        notes=n,bytes=total,python_bytes=python_report["embedded_bytes"],
                        exact_wrapper_parity=native.read_bytes()==reference.read_bytes(),exact_extraction=True))
                    native.unlink();reference.unlink();extracted.unlink()
                for force in (False,True):
                    native=folder/"native-v2.ghxo"
                    result=writer("--embed-v2",archive,native,256,256,n,"force" if force else "minimum").split()
                    count,blocks,prefix,index,total=map(int,result[:5]);indexed_blocks,indexed_notes=map(int,result[6:])
                    if count!=n or result[5]!=expected or total!=native.stat().st_size or total!=prefix+index+24:
                        raise RuntimeError("native v2 accounting")
                    if force and case in ("alternating","ternary") and indexed_notes!=n:raise RuntimeError("native v2 forced coverage")
                    if indexed_notes>sum(count for count,k in eligible if 2<=k<=4096):raise RuntimeError("ineligible indexed coverage")
                    with v2.View(native,n) as view:
                        if view.blocks!=blocks or view.record_hash.hex()!=expected:raise RuntimeError("native v2 identity")
                        tags=[view.reader.block_payload(i)[0] for i in range(view.blocks)]
                        if force and case=="ternary" and any(t not in (45,46,47,48,53) for t in tags):raise RuntimeError("tag45 forced coverage")
                        if len(tags)!=len(eligible):raise RuntimeError("partition changed")
                        for tag,(count,k) in zip(tags,eligible):
                            if (tag in (43,44) and k!=2) or (tag in (45,46,47,48) and not 3<=k<=256) or (tag in (49,50,51,52) and not 257<=k<=4096) or (tag==53 and not 2<=k<=256):raise RuntimeError("indexed alphabet mismatch")
                            if force and 2<=k<=4096 and tag not in (43,44,45,46,47,48,49,50,51,52,53):raise RuntimeError("eligible forced block missing")
                        for i in [0,n-1,*range(0,n,256)]:
                            if view.record_at(i)!=records[i]:raise RuntimeError("native v2 Python inverse")
                    audit=writer("--audit-ghxo",native,n).splitlines()
                    fields=audit[0].split()
                    if fields[0]!="audit" or fields[-1]!=expected:raise RuntimeError("v2 audit identity")
                    an,ab,ar,ap,ah,am,ai,at,az,ix=map(int,fields[1:-1])
                    if (an,ab,ai,at,az,ix)!=(n,blocks,index,24,total,indexed_notes) or ap+ah+am!=prefix:
                        raise RuntimeError("v2 audit accounting")
                    codec_rows=[list(map(int,line.split()[1:])) for line in audit[1:]]
                    if sum(c[1] for c in codec_rows)!=blocks or sum(c[2] for c in codec_rows)!=n or \
                       sum(c[2] for c in codec_rows if 43<=c[0]<=53)!=indexed_notes:
                        raise RuntimeError("v2 audit codec coverage")
                    nq=[0,n-1,*range(0,n,256)]
                    fast_lines,fast_stats=call(native,n,nq)
                    slow_lines,slow_stats=call(native,n,nq,auth=0)
                    if fast_lines!=slow_lines:raise RuntimeError("native v2 authenticated inverse")
                    if force and case=="ternary" and (not fast_stats["fast"] or not slow_stats["slow"]):raise RuntimeError("tag45 authentication path")
                    writer("--embed-v2",archive,native,256,256,n,"force",ok=False)
                    writer("--extract-v1",native,folder/"rejected.ghx",n,ok=False)
                    if (folder/"rejected.ghx").exists():raise RuntimeError("v2 extraction published")
                    row=dict(case=case,layout=layout,version=2,writer=True,force=force,notes=n,bytes=total,indexed_notes=indexed_notes,indexed_blocks=indexed_blocks)
                    report["rows"].append(row);print(json.dumps(row),flush=True);native.unlink()
                for version in (1,2):
                    dest=folder/"test.ghxo"
                    if version==1:v1.embed(archive,dest,256,n)
                    else:v2.build(archive,dest,256,256,n,True)
                    rng=random.Random(921);ordinals=[0,n-1,255,256]+[rng.randrange(n) for _ in range(128)]
                    lines,stats=call(dest,n,ordinals)
                    fallback,slow=call(dest,n,ordinals,auth=0)
                    tiny,tiny_stats=call(dest,n,ordinals,auth=1)
                    if lines!=fallback or lines!=tiny or not stats['enabled'] or slow['enabled'] or tiny_stats['enabled'] or slow['bytes'] or tiny_stats['bytes'] or stats['slow'] or slow['fast']:
                        raise RuntimeError('authentication mode parity')
                    if version==2 and case in ('alternating','ternary') and (not stats['fast'] or not slow['slow']):raise RuntimeError('indexed load counters')
                    if lines[0]!=f"{version} {n} {expected}" or len(lines)!=len(ordinals)+1:
                        raise RuntimeError("native identity")
                    with (v1.View if version==1 else v2.View)(dest,n) as view:
                        for i,line in zip(ordinals,lines[1:]):
                            b,f,c,h,s,note=line.split()
                            if tuple(map(int,(b,f,c,h)))!=view.locate(i) or (int(s),bytes.fromhex(note))!=records[i]:
                                raise RuntimeError("native ordinal mismatch")
                    wire=dest.read_bytes();bad=folder/"bad"
                    # Mutate the first physical note block after the verified open,
                    # then restore mtime and size. Authenticated cold loads must fail.
                    if version==2 and case in ('alternating','ternary'):
                        bad.write_bytes(wire)
                        stamp=bad.stat()
                        proc=subprocess.Popen([str(binary),str(bad),str(n)],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
                        try:
                            if proc.stdout.readline().strip()!=f'{version} {n} {expected}':raise RuntimeError('mutation open')
                            with bad.open('r+b') as f:
                                f.seek(8);c=f.read(1);f.seek(8);f.write(bytes([c[0]^1]));f.flush();os.fsync(f.fileno())
                            os.utime(bad,ns=(stamp.st_atime_ns,stamp.st_mtime_ns))
                            _,err=proc.communicate('0\n',timeout=30)
                            if proc.returncode!=1 or 'cold frame differs' not in err:raise RuntimeError('same-metadata mutation not rejected by frame proof: '+err)
                        finally:
                            if proc.poll() is None:proc.kill();proc.wait()
                        bad.unlink()
                    for damage in (wire[:-1],wire+b"\0",wire[:8]+bytes([wire[8]^1])+wire[9:]):
                        bad.write_bytes(damage);call(bad,n,ok=False)
                    bad.unlink();call(dest,n-1,ok=False);call(dest,n,[n],ok=False)
                    if digest(archive)!=before:raise RuntimeError("native source changed")
                    row=dict(case=case,layout=layout,version=version,notes=n,queries=len(ordinals),bytes=len(wire),authenticated=stats,fallback=slow)
                    report["rows"].append(row);print(json.dumps(row),flush=True);dest.unlink()
                archive.unlink()
        report["status"]="passed"
    except Exception as exc:
        report["error"]=str(exc);raise
    finally:
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
if __name__=="__main__":main()
