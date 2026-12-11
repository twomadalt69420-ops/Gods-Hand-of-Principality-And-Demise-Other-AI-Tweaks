#!/usr/bin/env python3
"""Fork-native tag 41 cross-language conformance; production stays unchanged."""
import argparse
import hashlib
import json
from pathlib import Path
import random
import struct
import sys
import tempfile
import time

from ghx_native_binary_entropy_gate import call
from ghx_research_gate import digest, run
from ghx_multisymbol_entropy_gate import fixture

def compare(binary,raw,reference,tmp):
    raw_path=tmp/"raw";payload_path=tmp/"payload"
    raw_path.write_bytes(raw)
    options=reference.candidates(raw)
    if not options:
        call(binary,"--encode-multi",raw_path,payload_path,ok=False)
        return None
    for wire,info in options:
        payload_path.write_bytes(wire)
        call(binary,"--decode-multi",payload_path,raw_path)
    started=time.perf_counter()
    call(binary,"--encode-multi",raw_path,payload_path)
    elapsed=time.perf_counter()-started
    native=payload_path.read_bytes()
    if reference.decode(native,len(raw))!=raw or reference.decode_independent(native,len(raw))!=raw:
        raise RuntimeError("native multisymbol inverse mismatch")
    call(binary,"--reject-production-multi",payload_path,raw_path)
    corruptions=[native[:-1],native+b"\0",bytes([255])+native[1:],
                 native[:1]+(reference.MAX+1).to_bytes(4,"little")+native[5:]]
    plain=next(w for w,m in options if m["outer_codec"]==0)
    # Mutations of the unwrapped model (not just outer compression).
    for pos,value in ((5,0),(6,2),(11,2),(12,0),(13,0),(14,0)):
        bad=bytearray(plain);bad[pos]=value
        if bad!=plain:corruptions.append(bytes(bad))
    for bad in corruptions:
        payload_path.write_bytes(bad)
        call(binary,"--decode-multi",payload_path,raw_path,ok=False)
    payload_path.write_bytes(native);raw_path.write_bytes(raw[:-1])
    call(binary,"--decode-multi",payload_path,raw_path,ok=False)
    return dict(native_bytes=len(native),python_best_bytes=min(len(w) for w,_ in options),
                python_candidates_decoded=len(options),native_encode_seconds=elapsed,
                malformed_rejected=len(corruptions)+1,production_dispatch_rejected=True)

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--engine",required=True,type=Path)
    p.add_argument("--upstream",required=True,type=Path)
    p.add_argument("--out",required=True,type=Path)
    a=p.parse_args()
    sys.path.insert(0,str(a.upstream.resolve()))
    import ghx_paged as paged
    import validate_paged
    import multisymbol_entropy_research as reference
    root=a.out.resolve();root.mkdir(parents=True)
    editor=a.engine.resolve()/"ghx-edit"
    binary=a.engine.resolve()/"ghx-binary-entropy-research-test"
    report={"status":"incomplete","research_only":True,"rows":[]}
    try:
        rng=random.Random(492)
        with tempfile.TemporaryDirectory() as work:
            tmp=Path(work)
            for k in (1,2,3,64,256,257):
                keys=[(i%7,br'[1e-2,1,-0.00,"\u0041\/",'+str(i).encode()+b']') for i in range(k)]
                ids=list(range(k))+[rng.randrange(k) for _ in range(4096)]
                raw=b"".join(struct.pack("<II",keys[i][0],len(keys[i][1]))+keys[i][1] for i in ids)
                result=compare(binary,raw,reference,tmp)
                if (result is not None)!=(3<=k<=256):raise RuntimeError("alphabet boundary")
                if result:
                    row=dict(case="lexical",distinct=k,notes=len(ids),**result)
                    report["rows"].append(row);print(json.dumps(row),flush=True)
            for case in ("singleton","binary","ternary_skewed","uniform64","context64","uniform256","alphabet257"):
                folder=root/case;folder.mkdir()
                source=folder/"source.json";n=4096
                expected,_=fixture(source,n,case);archive=folder/"native.ghx"
                run(editor,"--max-notes",n,source,"import-json",archive,"--profile","absolute",
                    "--block-size",8388608,"--page-rows",16,"--compact-blocks","--directory-groups",64,timeout=900)
                before=digest(archive);validated=validate_paged.validate(archive,n)
                if validated["actual_notes"]!=n or validated["record_sha256"]!=expected:raise RuntimeError("source mismatch")
                seen=0
                with paged.PagedReader(archive) as reader:
                    for i in range(reader.block_count):
                        codec,rows,size,checksum,payload=reader.block_payload(i)
                        raw=reader.decode_payload(codec,payload,size)
                        if hashlib.sha256(raw).digest()!=checksum:raise RuntimeError("block checksum")
                        seen+=rows;result=compare(binary,raw,reference,tmp)
                        if result:
                            row=dict(case=case,block=i,notes=rows,ordinary_payload_bytes=len(payload),**result)
                            report["rows"].append(row);print(json.dumps(row),flush=True)
                exported=folder/"export.json"
                run(editor,"--max-notes",n,archive,"export-json",exported)
                if seen!=n or digest(archive)!=before or digest(source)!=digest(exported):
                    raise RuntimeError("production archive changed")
                exported.unlink()
        report["status"]="passed"
    except Exception as exc:
        report["error"]=str(exc);raise
    finally:
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")

if __name__=="__main__":
    main()
