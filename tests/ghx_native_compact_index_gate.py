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
    import adaptive_entropy_index_research as adaptive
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
                        wire_path.write_bytes(expected)
                        adapted,meta=adaptive.adapt(expected,len(raw))
                        call("--adapt",raw_path,wire_path,out)
                        if out.read_bytes()!=adapted:raise RuntimeError("native adaptive bytes differ")
                        wire_path.write_bytes(adapted)
                        adaptive_result=json.loads(call("--check-adaptive",raw_path,wire_path,queries=queries))
                        if adaptive_result["queries"]!=len(ordinals):raise RuntimeError("adaptive query count")
                        for bad in (adapted[:-1],adapted+b"\0",adapted[:8+len(body)]+bytes([255])+adapted[9+len(body):]):
                            wire_path.write_bytes(bad);call("--check-adaptive",raw_path,wire_path,queries="0",ok=False)
                        row=dict(adaptive_bytes=len(adapted),selected_index_bytes=min(len(expected),len(adapted)),
                                 adaptive_modes=meta["modes"],adaptive_lookup=adaptive_result,
                                 case=case,notes=n,stride=stride,precision=p0,context=ctx,
                                 compact_bytes=len(expected),record_sha256=digest(raw_path),**result)
                        report["rows"].append(row);print(json.dumps(row),flush=True)
            # Build structurally valid index tables for malformed entropy bodies.
            # The replay can terminate correctly and every checkpoint can match,
            # while the original model/first-use/extent invariant is still false.
            # This specifically tests the new streaming canonical verifier.
            def make_body(ids,keys,p0,ctx,f):
                table=b"".join(struct.pack("<I",len(key))+key for key in keys)
                stream=binary.encode_ids(ids,p0,f,ctx)
                return binary.HEAD.pack(p0,ctx,len(ids),*f)+table+stream,stream
            keys=(struct.pack("<I",0)+b"[0,1,0]",struct.pack("<I",2)+b"[0,2,0]")
            ids=bytes([0,1])*512
            raw=b"".join(key[:4]+struct.pack("<I",len(key)-4)+key[4:] for key in (keys[i] for i in ids))
            raw_path.write_bytes(raw)
            for name,bad_ids,f in (
                ("noncanonical_frequencies",ids,(2047,2047)),
                ("first_key_one",bytes([1,0])*512,binary.train(bytes([1,0])*512,12,0)),
                ("unused_key",bytes(1024),binary.train(bytes(1024),12,0)),
            ):
                body,stream=make_body(bad_ids,keys,12,0,f)
                for stride in indexed.STRIDES:
                    points=indexed.checkpoints(stream,len(bad_ids),12,f,0,stride)
                    packed=compact.pack_points(points,stream,0)
                    wire=indexed.HEADER.pack(stride,len(body))+body+packed
                    wire_path.write_bytes(wire)
                    call("--check",raw_path,wire_path,queries="0",ok=False)
                    binary_path.write_bytes(binary.OUTER.pack(0,len(body))+body)
                    call("--compact",raw_path,binary_path,out,stride,ok=False)
                print(json.dumps({"malformed_model_rejected":name}),flush=True)
            # Valid tiny blocks have no checkpoint entries at any supported stride.
            tiny_ids=bytes([0,1])
            tiny=b"".join(key[:4]+struct.pack("<I",len(key)-4)+key[4:] for key in keys)
            raw_path.write_bytes(tiny)
            for original,info in binary.candidates(tiny):
                for stride in indexed.STRIDES:
                    binary_path.write_bytes(original)
                    call("--compact",raw_path,binary_path,out,stride)
                    wire=out.read_bytes()
                    if compact.View(wire,len(tiny)).verify()!=tiny:
                        raise RuntimeError("tiny wrapped conversion mismatch")
                    wire_path.write_bytes(wire)
                    call("--check",raw_path,wire_path,queries="0 1")
                    call("--adapt",raw_path,wire_path,out)
                    adapted=out.read_bytes()
                    if adapted!=adaptive.adapt(wire,len(tiny))[0]:raise RuntimeError("tiny adaptive mismatch")
                    wire_path.write_bytes(adapted);call("--check-adaptive",raw_path,wire_path,queries="0 1")
            # A valid body with the wrong expected decoded extent is rejected.
            raw_path.write_bytes(tiny[:-1])
            call("--check",raw_path,wire_path,queries="0",ok=False)
        report["status"]="passed"
    except Exception as exc:
        report["error"]=str(exc);raise
    finally:
        a.out.write_text(json.dumps(report,indent=2)+"\n")
if __name__=="__main__":
    main()
