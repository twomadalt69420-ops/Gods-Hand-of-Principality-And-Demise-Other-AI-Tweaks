#!/usr/bin/env python3
"""Compare compact native index conversion and verified ordinal lookup with Python."""
import argparse
import json
from pathlib import Path
import random
import struct
import subprocess
import sys
import tempfile

def main():
    p=argparse.ArgumentParser()
    p.add_argument("--bin",required=True,type=Path)
    p.add_argument("--upstream",required=True,type=Path)
    p.add_argument("--out",required=True,type=Path)
    a=p.parse_args()
    sys.path.insert(0,str(a.upstream.resolve()))
    import binary_symbol_entropy_research as binary
    import indexed_binary_entropy_research as indexed
    import compact_entropy_index_research as compact
    from ghx_research_gate import digest
    report={"status":"incomplete","research_only":True,"rows":[]}
    a.out.parent.mkdir(parents=True,exist_ok=True)
    try:
        rng=random.Random(92173)
        with tempfile.TemporaryDirectory() as work:
            root=Path(work);raw_path=root/"raw";binary_path=root/"binary";wire_path=root/"wire";out=root/"out"
            def call(*args,queries="",ok=True):
                result=subprocess.run([str(a.bin.resolve()),*map(str,args)],input=queries,text=True,capture_output=True,timeout=300)
                if result.returncode!=(0 if ok else 1):
                    raise RuntimeError(f"unexpected native return {result.returncode}: {result.stderr[-1000:]}")
                return result.stdout
            for case in ("alternating","sparse","random"):
                n=20000
                ids=[0,1]+[(i%2 if case=="alternating" else int(i%997==0) if case=="sparse" else rng.getrandbits(1)) for i in range(2,n)]
                keys=((0,b'[0,1,0]'),(2,b'[0,2,0]'))
                raw=b"".join(struct.pack("<II",keys[i][0],len(keys[i][1]))+keys[i][1] for i in ids)
                raw_path.write_bytes(raw)
                options=binary.candidates(raw)
                for stride in indexed.STRIDES:
                    for original,info in options:
                        if info["outer_codec"]!=0:continue
                        body=original[5:]
                        p0,ctx,rows,f,k,stream=binary.parse_body(body,len(raw))
                        old=indexed.HEADER.pack(stride,len(body))+body+indexed.checkpoints(stream,rows,p0,f,ctx,stride)
                        expected,_=compact.compact(old,len(raw))
                        binary_path.write_bytes(original);wire_path.write_bytes(expected)
                        call("--compact",raw_path,binary_path,out,stride)
                        if out.read_bytes()!=expected:raise RuntimeError("native compact bytes differ")
                        ordinals=sorted({0,n-1,*range(stride,n,stride),*(i-1 for i in range(stride,n,stride))})
                        ordinals += [rng.randrange(n) for _ in range(128)]
                        queries=" ".join(map(str,ordinals))
                        result=json.loads(call("--check",raw_path,wire_path,queries=queries))
                        if result["queries"]!=len(ordinals):raise RuntimeError("query count")
                        for bad in (expected[:-1],expected+b"\0",bytes([0,0,0,0])+expected[4:]):
                            wire_path.write_bytes(bad);call("--check",raw_path,wire_path,queries="0",ok=False)
                        bad=bytearray(expected);bad[8+len(body)]^=1
                        wire_path.write_bytes(bad);call("--check",raw_path,wire_path,queries="0",ok=False)
                        row=dict(case=case,notes=n,stride=stride,precision=p0,context=ctx,
                                 compact_bytes=len(expected),record_sha256=digest(raw_path),**result)
                        report["rows"].append(row);print(json.dumps(row),flush=True)
        report["status"]="passed"
    except Exception as exc:
        report["error"]=str(exc);raise
    finally:
        a.out.write_text(json.dumps(report,indent=2)+"\n")
if __name__=="__main__":
    main()
