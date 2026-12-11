#!/usr/bin/env python3
"""Cross-check experimental tag 40 on actual fork-generated GHX blocks.

Only raw research payloads are passed to the isolated executable. The
ordinary archive reader must remain unable to dispatch the experimental tag.
"""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time

from ghx_research_gate import digest, run
from ghx_binary_entropy_gate import fixture

def call(binary,*args,ok=True):
    p=subprocess.run([str(binary),*map(str,args)],capture_output=True,timeout=300)
    # A crash is not a successful corruption rejection.
    if p.returncode!=(0 if ok else 1):
        raise RuntimeError(f"unexpected native return {p.returncode}: {p.stderr[-1000:]}")

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--engine",required=True,type=Path)
    p.add_argument("--upstream",required=True,type=Path)
    p.add_argument("--out",required=True,type=Path)
    a=p.parse_args()
    sys.path.insert(0,str(a.upstream.resolve()))
    import ghx_paged as paged
    import validate_paged
    import binary_symbol_entropy_research as reference
    root=a.out.resolve();root.mkdir(parents=True)
    editor=a.engine.resolve()/"ghx-edit"
    binary=a.engine.resolve()/"ghx-binary-entropy-research-test"
    report={"status":"incomplete","research_only":True,"rows":[]}
    try:
        # Also run upstream's original cross-language lexical fixtures against
        # this fork-linked executable, not the standalone upstream library.
        subprocess.run([sys.executable,str(a.upstream.resolve()/"tests/native_binary_entropy_research.py"),str(binary)],
                       env={**__import__("os").environ,"PYTHONPATH":str(a.upstream.resolve())},check=True,timeout=1800)
        for case in ("singleton","alternating","sparse","bursty","random","three_keys"):
            folder=root/case;folder.mkdir()
            src=folder/"source.json";n=4096
            expected,_=fixture(src,n,case)
            archive=folder/"native.ghx"
            run(editor,"--max-notes",n,src,"import-json",archive,"--profile","absolute",
                "--block-size",65536,"--page-rows",16,"--compact-blocks","--directory-groups",64,timeout=900)
            before=digest(archive)
            info=validate_paged.validate(archive,n)
            if info["record_sha256"]!=expected or info["actual_notes"]!=n:
                raise RuntimeError("native fixture identity mismatch")
            seen=eligible=0
            with paged.PagedReader(archive) as reader, tempfile.TemporaryDirectory() as tmp:
                raw_path=Path(tmp)/"raw";payload_path=Path(tmp)/"payload"
                for block in range(reader.block_count):
                    codec,rows,size,checksum,payload=reader.block_payload(block)
                    raw=reader.decode_payload(codec,payload,size)
                    if hashlib.sha256(raw).digest()!=checksum:
                        raise RuntimeError("native raw checksum mismatch")
                    seen+=rows;raw_path.write_bytes(raw)
                    options=reference.candidates(raw)
                    if not options:
                        call(binary,"--encode",raw_path,payload_path,ok=False)
                        continue
                    eligible+=rows
                    for wire,model in options:
                        if model["rows"]!=rows:
                            raise RuntimeError("missing explicit record")
                        payload_path.write_bytes(wire)
                        call(binary,"--decode",payload_path,raw_path)
                    start=time.perf_counter()
                    call(binary,"--encode",raw_path,payload_path)
                    elapsed=time.perf_counter()-start
                    native=payload_path.read_bytes()
                    if reference.decode(native,size)!=raw or reference.decode_independent(native,size)!=raw:
                        raise RuntimeError("native encoder differs from Python inverses")
                    call(binary,"--reject-production",payload_path,raw_path)
                    corruptions=(native[:-1],native+b"\0",bytes([255])+native[1:],
                                 native[:1]+(reference.MAX+1).to_bytes(4,"little")+native[5:])
                    for bad in corruptions:
                        payload_path.write_bytes(bad);call(binary,"--decode",payload_path,raw_path,ok=False)
                    payload_path.write_bytes(native);raw_path.write_bytes(raw[:-1])
                    call(binary,"--decode",payload_path,raw_path,ok=False)
                    raw_path.write_bytes(raw)
                    row={"case":case,"block":block,"notes":rows,"native_codec":codec,
                         "ordinary_payload_bytes":len(payload),"native_research_payload_bytes":len(native),
                         "python_best_payload_bytes":min(len(w) for w,_ in options),
                         "native_encode_seconds":elapsed,"python_candidates_decoded":len(options),
                         "production_dispatch_rejected":True,"malformed_cases_rejected":len(corruptions)+1}
                    report["rows"].append(row);print(json.dumps(row),flush=True)
            if seen!=n or (case in ("singleton","three_keys") and eligible) or digest(archive)!=before:
                raise RuntimeError("fixture eligibility or source mutation")
            exported=folder/"export.json"
            run(editor,"--max-notes",n,archive,"export-json",exported)
            if digest(exported)!=digest(src):
                raise RuntimeError("production roundtrip mismatch")
            exported.unlink()
        if not report["rows"]:
            raise RuntimeError("no eligible fixture")
        report["status"]="passed"
    except Exception as exc:
        report["error"]=str(exc);raise
    finally:
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")

if __name__=="__main__":
    main()
