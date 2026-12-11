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
    try:
        n=4096
        for case in ("alternating","mixed","unique"):
            folder=root/case;folder.mkdir()
            src=folder/"source.json";records,expected=fixture(src,n,case)
            for layout in ("plain","grouped"):
                archive=folder/f"{layout}.ghx"
                args=["--profile","fast","--block-size",1024,"--page-rows",16,"--compact-blocks"]
                if layout=="grouped":args+=["--directory-groups",64]
                run(editor,"--max-notes",n,src,"import-json",archive,*args)
                before=digest(archive)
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
                    if version==2 and case=='alternating' and (not stats['fast'] or not slow['slow']):raise RuntimeError('indexed load counters')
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
                    if version==2 and case=='alternating':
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
