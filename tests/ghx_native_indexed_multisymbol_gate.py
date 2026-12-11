#!/usr/bin/env python3
"""Exact native/Python tag45 conformance for every model and stride."""
import argparse
import hashlib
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
    import indexed_multisymbol_entropy_research as reference
    a.out.parent.mkdir(parents=True,exist_ok=True)
    report={"status":"incomplete","research_only":True,"rows":[]}
    def call(*args,queries=b"",ok=True):
        r=subprocess.run([str(a.bin.resolve()),*map(str,args)],input=queries,capture_output=True,timeout=300)
        if r.returncode!=(0 if ok else 1):raise RuntimeError(f"native result {r.returncode}: {r.stderr[-1000:]}")
        return r.stdout
    try:
        rng=random.Random(92173)
        with tempfile.TemporaryDirectory() as tmp:
            root=Path(tmp);raw_file=root/"raw";wire_file=root/"wire";out=root/"out"
            for k in (1,2,3,17,64,256,257):
                keys=[(i%7,br'[1e-2,1,-0.00,"\u0041\/",'+str(i).encode()+b']') for i in range(k)]
                n=6000;ids=list(range(k))+[rng.randrange(k) for _ in range(n-k)]
                records=[struct.pack("<II",keys[i][0],len(keys[i][1]))+keys[i][1] for i in ids]
                raw=b"".join(records);raw_file.write_bytes(raw)
                for stride in reference.STRIDES:
                    call("encode",raw_file,stride,out)
                    stream=out.read_bytes();pos=0;native=[]
                    while pos<len(stream):
                        size,=struct.unpack_from("<I",stream,pos);pos+=4
                        if not 0<size<=len(stream)-pos:raise RuntimeError("native candidate extent")
                        native.append(stream[pos:pos+size]);pos+=size
                    python=[w for w,_ in reference.candidates(raw,(stride,))]
                    if set(native)!=set(python) or len(native)!=len(python):
                        raise RuntimeError("tag45 candidate byte mismatch")
                    if not 3<=k<=256:
                        if native:raise RuntimeError("ineligible alphabet accepted")
                        continue
                    if len(native)!=4:raise RuntimeError("missing model")
                    ordinals=sorted({0,n-1,*range(stride,n,stride),*(i-1 for i in range(stride,n,stride))})
                    ordinals += [rng.randrange(n) for _ in range(128)]
                    queries=(" ".join(map(str,ordinals))+"\n").encode()
                    expected=b"".join(records[i] for i in ordinals)
                    for w in native:
                        view=reference.View(w,len(raw));view.verify(hashlib.sha256(raw).digest())
                        if any(view.record_at(i)!=keys[ids[i]] for i in ordinals):raise RuntimeError("Python lookup")
                        wire_file.write_bytes(w)
                        if call("query",raw_file,wire_file,queries=queries)!=expected:raise RuntimeError("native lookup")
                        call("query",raw_file,wire_file,queries=str(n).encode(),ok=False)
                        for bad in (w[:-1],w+b"\0",b"\0"*4+w[4:]):
                            wire_file.write_bytes(bad);call("query",raw_file,wire_file,queries=b"0",ok=False)
                        row=dict(alphabet=k,notes=n,stride=stride,payload_bytes=len(w),queries=len(ordinals),record_sha256=hashlib.sha256(raw).hexdigest())
                        report["rows"].append(row);print(json.dumps(row),flush=True)
        report["status"]="passed"
    except Exception as exc:
        report["error"]=str(exc);raise
    finally:
        a.out.write_text(json.dumps(report,indent=2)+"\n")
if __name__=="__main__":main()
