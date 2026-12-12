#!/usr/bin/env python3
"""Measure strict GHE4 archives; source contains each note individually."""
import argparse
import hashlib
import json
from pathlib import Path
import random
import struct
import subprocess
import time
from ghx_research_gate import digest,run

def main():
    p=argparse.ArgumentParser()
    p.add_argument("--engine",required=True,type=Path)
    p.add_argument("--out",required=True,type=Path)
    p.add_argument("--notes",type=int,choices=(1000000,10000000,100000000),default=1000000)
    p.add_argument("--case",choices=("alternating","ternary","mixed"),required=True)
    a=p.parse_args()
    root=a.out.resolve();root.mkdir(parents=True)
    editor=a.engine.resolve()/"ghx-edit";binary=a.engine.resolve()/"ghx-embedded-ordinal-research-test"
    report=dict(status="incomplete",case=a.case,notes=a.notes,rows=[])
    n=a.notes
    def call(*args,query=""):
        r=subprocess.run([str(binary),*map(str,args)],input=query,text=True,capture_output=True,timeout=18000)
        if r.returncode:raise RuntimeError(r.stderr[-2000:])
        return r.stdout.splitlines()
    def note(i):
        if a.case=="alternating":s=i%2
        elif a.case=="ternary":s=i%3
        else:s=i%2 if (i//65536)%2==0 else 2+((i*2654435761 ^ (i>>5))%1024)
        return b"[%d,1,0]"%s
    def save():
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
    try:
        matched={}
        src=root/"source.json";h=hashlib.sha256();raw_bytes=0
        with src.open("wb") as out:
            out.write(b'{"song":{"notes":[{"sectionNotes":[')
            for i in range(n):
                b=note(i)
                if i:out.write(b",")
                out.write(b)
                record=struct.pack("<II",0,len(b))+b;h.update(record);raw_bytes+=len(record)
            out.write(b"]}]}}")
        expected=h.hexdigest()
        report.update(record_sha256=expected,source_json_bytes=src.stat().st_size,raw_record_bytes=raw_bytes)
        source=root/"source.ghx"
        run(editor,"--max-notes",n,src,"import-json",source,"--profile","fast",
            "--block-size",8388608,"--page-rows",16,"--compact-blocks",timeout=18000)
        before=digest(source)
        rng=random.Random(92173)
        ordinals=sorted(set([0,n-1,255,256,16383,16384,65535,65536]+[rng.randrange(n) for _ in range(128)]))
        for target in (4<<20,7<<20):
            for local in (16384,65536):
                for version in (3,4,5):
                    dest=root/"trial.ghxo"
                    start=time.perf_counter()
                    f=call(f"--embed-v{version}",source,dest,4096,local,n,target)[0].split()
                    build_seconds=time.perf_counter()-start
                    count,blocks,prefix,index,total=map(int,f[:5])
                    if count!=n or f[5]!=expected or total!=dest.stat().st_size or total!=prefix+index+24:
                        raise RuntimeError("strict physical identity")
                    start=time.perf_counter()
                    audit=call("--audit-ghxo",dest,n);s=audit[0].split();ex=audit[1].split()
                    if s[0]!="audit" or s[-1]!=expected or ex[0]!="explicit":
                        raise RuntimeError("strict audit header")
                    an,ab,ar,ap,ah,am,ai,at,az,ix=map(int,s[1:-1])
                    ids,bits,packed,pages,directory,dictionary,header=map(int,ex[1:])
                    widths={int(r.split()[1]):int(r.split()[2]) for r in audit if r.startswith("width ")}
                    codecs=[list(map(int,r.split()[1:])) for r in audit if r.startswith("codec ")]
                    if (an,ab,ar,ai,at,az)!=(n,blocks,raw_bytes,index,24,total) or ap+ah+am!=prefix:
                        raise RuntimeError("strict physical accounting")
                    if ids!=n or bits<n or sum(widths.values())!=n or sum(w*c for w,c in widths.items())!=bits:
                        raise RuntimeError("strict ID accounting")
                    allowed={54} if version==3 else {54,55} if version==4 else {54,55,56}
                    if pages+directory+dictionary+header!=ap or packed*8<bits or any(c[0] not in allowed for c in codecs) or [sum(c[j] for c in codecs) for j in range(1,6)]!=[blocks,n,raw_bytes,ap,ah]:
                        raise RuntimeError("strict component accounting")
                    if a.case=="alternating" and bits!=n:raise RuntimeError("binary one-bit IDs")
                    if a.case=="ternary" and bits!=2*n:raise RuntimeError("ternary two-bit IDs")
                    lines=call(dest,n,query=" ".join(map(str,ordinals)))
                    if lines[0]!=f"{version} {n} {expected}" or len(lines)!=len(ordinals)+1:
                        raise RuntimeError("strict native identity")
                    for i,line in zip(ordinals,lines[1:]):
                        if int(line.split()[-2])!=0 or bytes.fromhex(line.split()[-1])!=note(i):
                            raise RuntimeError("strict ordinal inverse")
                    if digest(source)!=before:raise RuntimeError("strict source changed")
                    row=dict(version=version,codec_counts={c[0]:c[1] for c in codecs},raw_target=target,local_stride=local,global_stride=4096,notes=n,blocks=blocks,
                             explicit_ids=ids,logical_id_bits=bits,logical_bits_per_note=bits/n,packed_id_bytes=packed,
                             stored_page_bytes=pages,explicit_directory_bytes=directory,explicit_dictionary_bytes=dictionary,
                             explicit_header_bytes=header,frame_header_bytes=ah,prefix_other_bytes=am,index_bytes=index,
                             trailer_bytes=24,payload_bytes=ap,total_bytes=total,physical_bits_per_note=8*total/n,
                             width_counts=widths,build_seconds=build_seconds,verify_seconds=time.perf_counter()-start,
                             ordinal_samples=len(ordinals),record_sha256=expected,archive_sha256=digest(dest))
                    key=(target,local)
                    if version==3:matched[key]=row
                    elif version==4:
                        parent=matched[key]
                        if (ids,bits,packed,pages,directory,header,blocks)!=(parent["explicit_ids"],parent["logical_id_bits"],parent["packed_id_bytes"],parent["stored_page_bytes"],parent["explicit_directory_bytes"],parent["explicit_header_bytes"],parent["blocks"]) or dictionary>parent["explicit_dictionary_bytes"] or ap>parent["payload_bytes"]:
                            raise RuntimeError("adaptive dictionary matched component regression")
                        row["dictionary_saved_bytes"]=parent["explicit_dictionary_bytes"]-dictionary
                        row["matched_v3_total_bytes"]=parent["total_bytes"]
                        row["total_saved_bytes"]=parent["total_bytes"]-total
                        matched[(target,local,4)]=row
                    else:
                        parent=matched[(target,local,4)]
                        if (ids,bits,packed,pages,directory,dictionary,blocks)!=(parent["explicit_ids"],parent["logical_id_bits"],parent["packed_id_bytes"],parent["stored_page_bytes"],parent["explicit_directory_bytes"],parent["explicit_dictionary_bytes"],parent["blocks"]) or header>=parent["explicit_header_bytes"] or parent["payload_bytes"]-ap!=parent["explicit_header_bytes"]-header:
                            raise RuntimeError("compact header matched component regression")
                        row["header_saved_bytes"]=parent["explicit_header_bytes"]-header
                        row["matched_v4_total_bytes"]=parent["total_bytes"]
                        row["total_saved_bytes"]=parent["total_bytes"]-total
                    report["rows"].append(row);print(json.dumps(row),flush=True);save();dest.unlink()
        report["best"]=min(report["rows"],key=lambda r:r["total_bytes"])
        report["best_by_version"]={v:min((r for r in report["rows"] if r["version"]==v),key=lambda r:r["total_bytes"]) for v in (3,4,5)}
        report["status"]="passed";src.unlink();source.unlink()
    except Exception as exc:
        report["error"]=str(exc);raise
    finally:
        save()
if __name__=="__main__":main()
