#!/usr/bin/env python3
"""Independent interoperability matrix: installed Python, standalone C++, engine.
Only ordinary GHX revisions 1–8 are in scope; no GHXI/GHXH claim.
"""
import argparse
from decimal import Decimal
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import zlib

def run(*args, ok=True):
    p = subprocess.run([str(x) for x in args], capture_output=True, timeout=180)
    if (p.returncode == 0) != ok:
        raise RuntimeError(f"{args}: exit {p.returncode}: {p.stderr.decode(errors='replace')[-4000:]}")
    return p.stdout

def canonical(x):
    return json.dumps(x, separators=(",", ":"), ensure_ascii=True).encode("ascii")

def read_json(path):
    return json.loads(path.read_text(encoding="utf-8"), parse_float=Decimal)

def fixture(path, n):
    sections = []
    raw = bytearray()
    for start in range(0,n,128):
        sec = len(sections)
        notes = []
        for i in range(start,min(start+128,n)):
            # Individually serialized duplicates and coincident notes.
            j = i if i % 19 else max(0,i-1)
            note = [j*4, j%8, (j%5)*7, "Alt Animation"] if j%7==0 else [j*4,j%8,(j%5)*7]
            notes.append(note)
            data = canonical(note)
            raw.extend(struct.pack("<II",sec,len(data)))
            raw.extend(data)
        sections.append({"sectionNotes":notes,"mustHitSection":bool(sec%2),"sectionBeats":4,
                         "changeBPM":False,"bpm":120,"custom":{"value":sec}})
    sections.append({"sectionNotes":[],"mustHitSection":False,"sectionBeats":4})
    chart = {"song":{"song":"interop","bpm":120,"keyCount":4,"speed":1,"notes":sections,
                     "events":[[12,[["Hey!","1",""]]]],"custom":{"x":[1,2]}}}
    path.write_bytes(canonical(chart))
    return bytes(raw)

def header(path):
    with path.open("rb") as f:
        magic,rev=struct.unpack("<4sI",f.read(8))
        if magic != b"GHX1":
            raise RuntimeError("invalid magic")
        if rev<3:
            return rev,rev,0,None
        f.seek(-52,2)
        magic,start,n,digest=struct.unpack("<4sQQ32s",f.read(52))
        f.seek(start)
        root=f.read(n)
        if hashlib.sha256(root).digest()!=digest:
            raise RuntimeError("invalid root checksum")
        data=root[9:]
        if root[0]==1:
            data=zlib.decompress(data)
        if len(data)!=struct.unpack_from("<Q",root,1)[0]:
            raise RuntimeError("root length mismatch")
        meta=json.loads(data)
        return rev,meta.get("base_revision",rev),meta.get("directory_groups",0),meta

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--engine",type=Path,required=True)
    p.add_argument("--native",type=Path,required=True)
    p.add_argument("--python-bin",type=Path,required=True)
    p.add_argument("--out",type=Path,required=True)
    p.add_argument("--notes",type=int,default=600)
    a=p.parse_args()
    if not 2<=a.notes<=100000:
        p.error("fixture must have 2..100000 explicit records")
    root=a.out.resolve();root.mkdir(parents=True)
    src=root/"source.json"
    n=a.notes
    raw=fixture(src,n)
    truth=read_json(src)
    records_hash=hashlib.sha256(raw).hexdigest()
    editor=a.engine.resolve()/"ghx-edit"
    gameplay=a.engine.resolve()/"ghx-paged-play"
    native=a.native.resolve()
    py=a.python_bin.resolve()
    pytool=py/"ghx-tool"
    paths=[]
    report={"notes":n,"expected_record_sha256":records_hash,"archives":[],"corruptions":[],"status":"incomplete"}
    def add(producer,rev,base,width,path):
        actual=header(path)[:3]
        if actual!=(rev,base,width):
            raise RuntimeError(f"{producer}: layout {actual} expected {(rev,base,width)}")
        paths.append((producer,rev,base,width,path))
    def engine_args(*args):
        return [editor,"--max-notes",n,*args]
    def produce(producer):
        bases={}
        for base in range(1,8):
            if producer=="engine" and base==1:
                continue # engine CLI imports indexed archives
            target=root/f"{producer}-{base}.ghx"
            if producer=="engine":
                flags=["--profile","fast","--block-size",128]
                if base>=3:flags+=["--page-rows",1]
                if base>=4:flags+=["--compact-blocks"]
                if base>=6:flags+=["--section-rows",1]
                if base in (5,7):flags+=["--force-models"]
                run(*engine_args(src,"import-json",target,*flags))
            elif producer=="native":
                flags=["--profile","fast","--block-size",128,"--max-notes",n]
                if base>=2:flags+=["--indexed"]
                if base>=3:flags+=["--page-rows",1]
                if base>=4:flags+=["--compact-blocks"]
                if base>=6:flags+=["--section-rows",1]
                if base in (5,7):flags+=["--force-trained"]
                run(native,"pack",src,target,*flags)
            else:
                flags=["--profile","fast","--block-size",128,"--max-notes",n]
                if base<=2:
                    if base==2:flags+=["--indexed"]
                    run(py/"ghx","pack",src,target,*flags)
                elif base in (5,7):
                    run(py/"ghx-train",bases[base-1],target,"--force","--max-notes",n)
                else:
                    flags+=["--page-rows",1]
                    if base>=4:flags+=["--compact-blocks"]
                    if base>=6:flags+=["--section-rows",1]
                    run(py/"ghx-paged","pack",src,target,*flags)
            bases[base]=target
            add(producer,base,base,0,target)
        for base in range(4,8):
            for width in (16,64,256):
                target=root/f"{producer}-8-{base}-{width}.ghx"
                if producer=="engine":
                    # Test the direct writer (including direct trained grouping).
                    flags=["--profile","fast","--block-size",128,"--page-rows",1,
                           "--compact-blocks","--directory-groups",width]
                    if base>=6:flags+=["--section-rows",1]
                    if base in (5,7):flags+=["--force-models"]
                    run(*engine_args(src,"import-json",target,*flags))
                elif producer=="native":
                    run(native,"reframe-groups",bases[base],target,"--widths",width,"--force","--max-notes",n)
                else:
                    run(py/"ghx-grouped",bases[base],target,"--widths",width,"--force","--max-notes",n)
                add(producer,8,base,width,target)
    try:
        for producer in ("python","native","engine"):
            produce(producer)
        assert len(paths)==56
        for producer,rev,base,width,path in paths:
            native_raw=run(native,"records",path,"--max-notes",n)
            assert native_raw==raw, (producer,rev,base,width,"native record bytes")
            pcheck=json.loads(run(pytool,"validate",path,"--max-notes",n))
            ncheck=json.loads(run(native,"validate",path,"--max-notes",n))
            assert pcheck["actual_notes"]==ncheck["actual_notes"]==n
            pyout=root/"python-export.json";engineout=root/"engine-export.json"
            run(pytool,"unpack",path,pyout,"--max-notes",n)
            assert read_json(pyout)==truth
            pyout.unlink()
            run(*engine_args(path,"export-json",engineout))
            assert read_json(engineout)==truth
            assert engineout.read_bytes()==src.read_bytes()
            engineout.unlink()
            result={"producer":producer,"revision":rev,"base_revision":base,"width":width,
                    "archive_bytes":path.stat().st_size,"record_sha256":hashlib.sha256(native_raw).hexdigest()}
            if rev>=2:
                stats=json.loads(run(gameplay,path,"--admission-only","--max-notes",n,
                                     "--gameplay-index-bytes",0,"--verify-ordinals"))
                assert stats["verified_notes"]==n and stats["disk_backed"]
                assert stats["verified_ordinals"]==[0,n-1]
                result["gameplay_admission"]=True
            report["archives"].append(result)
            print(json.dumps(result),flush=True)
            if rev==8:
                _,_,_,meta=header(path)
                at=meta["directory"]
                for region,offset in (("table",at),("group",at+48*((int(meta["blocks"])+int(meta["page_rows"])-1)//int(meta["page_rows"])+width-1)//width)):
                    # Compute group data start from exact number of directory pages.
                    if region=="group":
                        pages=(meta["blocks"]+meta["page_rows"]-1)//meta["page_rows"]
                        offset=at+48*((pages+width-1)//width)
                    bad=root/"bad.ghx";data=bytearray(path.read_bytes());data[offset]^=1;bad.write_bytes(data)
                    run(native,"validate",bad,"--max-notes",n,ok=False)
                    run(pytool,"validate",bad,"--max-notes",n,ok=False)
                    refused=root/"refused.json"
                    run(*engine_args(bad,"export-json",refused),ok=False)
                    assert not refused.exists()
                    bad.unlink()
                    report["corruptions"].append({"producer":producer,"base_revision":base,"width":width,"region":region,"rejected_by_all":True})
        report["status"]="passed"
    except Exception as exc:
        report["error"]=str(exc)
        raise
    finally:
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")

if __name__=="__main__":
    main()
