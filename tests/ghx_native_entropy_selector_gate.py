#!/usr/bin/env python3
"""Independent selection oracle for the isolated native entropy selector."""
import argparse
import hashlib
import json
from pathlib import Path
import random
import struct
import subprocess
import sys
import tempfile

from ghx_research_gate import digest, run
from ghx_joint_entropy_gate import fixture

def call(binary,*args,ok=True):
    p=subprocess.run([str(binary),*map(str,args)],capture_output=True,timeout=900)
    if p.returncode!=(0 if ok else 1):
        raise RuntimeError(f"unexpected exit {p.returncode}: {p.stderr[-1000:]}")
    return p.stdout

def compare(binary,raw,profile,work,base,binary_ref,multi_ref,validator):
    raw_path=work/"raw";output=work/"wire"
    raw_path.write_bytes(raw)
    call(binary,"--baseline-"+profile,raw_path,output)
    native=output.read_bytes()
    options=[native]
    sizes={}
    keys=len(set(base.records(raw)))
    for tag,flag,ref,eligible in ((40,"--encode",binary_ref,keys==2),
                                  (41,"--encode-multi",multi_ref,3<=keys<=256)):
        if not eligible:
            sizes[tag]=0
            call(binary,flag,raw_path,output,ok=False)
            continue
        call(binary,flag,raw_path,output)
        payload=output.read_bytes()
        if ref.decode(payload,len(raw))!=raw or ref.decode_independent(payload,len(raw))!=raw:
            raise RuntimeError("standalone experimental inverse mismatch")
        options.append(bytes([tag])+payload)
        sizes[tag]=len(payload)
    # Stable ties prefer the original native candidate.
    expected=min(options,key=len)
    stats=json.loads(call(binary,"--select-"+profile,raw_path,output))
    actual=output.read_bytes()
    if actual!=expected:
        raise RuntimeError("selector differs from independent candidate comparison")
    if stats!={"native_codec":native[0],"native_bytes":len(native)-1,
               "binary_bytes":sizes[40],"multisymbol_bytes":sizes[41],
               "selected_codec":actual[0],"selected_bytes":len(actual)-1}:
        raise RuntimeError("selection accounting mismatch")
    call(binary,"--decode-selected",output,raw_path)
    if actual[0] in (40,41):
        ref=binary_ref if actual[0]==40 else multi_ref
        if ref.decode(actual[1:],len(raw))!=raw or ref.decode_independent(actual[1:],len(raw))!=raw:
            raise RuntimeError("selected research inverse mismatch")
        output.write_bytes(actual[1:])
        call(binary,"--reject-production" if actual[0]==40 else "--reject-production-multi",output,raw_path)
    else:
        if validator.decode(actual[0],actual[1:],len(raw))!=raw:
            raise RuntimeError("selected ordinary inverse mismatch")
    output.write_bytes(bytes([255])+actual[1:])
    call(binary,"--decode-selected",output,raw_path,ok=False)
    return dict(stats,distinct=keys,notes=sum(1 for _ in base.records(raw)),
                saved_bytes=len(native)-len(actual))

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--engine",required=True,type=Path)
    p.add_argument("--upstream",required=True,type=Path)
    p.add_argument("--out",required=True,type=Path)
    a=p.parse_args()
    sys.path.insert(0,str(a.upstream.resolve()))
    import ghx_paged as paged
    import validate_paged as validator
    import record_dictionary_research as base
    import binary_symbol_entropy_research as binary_ref
    import multisymbol_entropy_research as multi_ref
    root=a.out.resolve();root.mkdir(parents=True)
    editor=a.engine.resolve()/"ghx-edit"
    binary=a.engine.resolve()/"ghx-binary-entropy-research-test"
    report={"status":"incomplete","research_only":True,"rows":[]}
    def record(row):
        report["rows"].append(row);print(json.dumps(row),flush=True)
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
    try:
        rng=random.Random(92173)
        with tempfile.TemporaryDirectory() as tmp:
            work=Path(tmp)
            for k in (1,2,3,64,256,257):
                keys=[(i%7,br'[1e-2,1,-0.00,"\u0041\/",'+str(i).encode()+b']') for i in range(k)]
                ids=list(range(k))+[rng.randrange(k) for _ in range(4096)]
                raw=b"".join(struct.pack("<II",keys[i][0],len(keys[i][1]))+keys[i][1] for i in ids)
                for profile in ("fast","absolute"):
                    record(dict(case="lexical",profile=profile,**compare(binary,raw,profile,work,base,binary_ref,multi_ref,validator)))
            src=root/"source.json";n=10000;expected,_=fixture(src,n)
            archive=root/"native.ghx"
            run(editor,"--max-notes",n,src,"import-json",archive,"--profile","fast",
                "--block-size",16384,"--page-rows",16,"--compact-blocks","--directory-groups",64,timeout=900)
            before=digest(archive);v=validator.validate(archive,n)
            if v["actual_notes"]!=n or v["record_sha256"]!=expected:raise RuntimeError("archive source mismatch")
            seen=0;ordered=hashlib.sha256()
            with paged.PagedReader(archive) as reader:
                for i in range(reader.block_count):
                    codec,rows,size,checksum,payload=reader.block_payload(i)
                    raw=reader.decode_payload(codec,payload,size)
                    if hashlib.sha256(raw).digest()!=checksum:raise RuntimeError("raw checksum")
                    seen+=rows;ordered.update(raw)
                    record(dict(case="native_archive",block=i,profile="fast",
                                **compare(binary,raw,"fast",work,base,binary_ref,multi_ref,validator)))
            if seen!=n or ordered.hexdigest()!=expected or digest(archive)!=before:
                raise RuntimeError("archive identity changed")
            export=root/"export.json"
            run(editor,"--max-notes",n,archive,"export-json",export)
            if digest(export)!=digest(src):raise RuntimeError("ordinary export mismatch")
            export.unlink()
        for tag in (40,41):
            if not any(r["selected_codec"]==tag for r in report["rows"]):
                raise RuntimeError(f"no winning experimental tag {tag}")
        if not any(r["selected_codec"]<40 for r in report["rows"]):
            raise RuntimeError("no native fallback")
        report["status"]="passed"
    except Exception as exc:
        report["error"]=str(exc);raise
    finally:
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")

if __name__=="__main__":
    main()
