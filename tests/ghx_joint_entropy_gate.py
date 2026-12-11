#!/usr/bin/env python3
"""Count native, binary, multialphabet and joint experimental archives.

Research-only counting sinks; no experimental GHX is published.
"""
import argparse
from contextlib import ExitStack
import hashlib
import json
from pathlib import Path
import random
import struct
import sys
import tempfile

from ghx_research_gate import digest, run

MODES = {"native": (), "binary": (40,), "multi": (41,), "joint": (40,41)}

def fixture(path, n):
    rng = random.Random(39173)
    h = hashlib.sha256()
    counts = [0]*5
    with path.open("wb") as out:
        out.write(b'{"song":{"song":"joint entropy","bpm":120,"keyCount":4,"notes":[{"mustHitSection":false,"sectionNotes":[')
        for i in range(n):
            phase = min(4, i*5//n)
            j = i-(phase*n+4)//5
            if phase == 0:
                symbol = 0
            elif phase == 1:
                symbol = 1+rng.randrange(2)
            elif phase == 2:
                symbol = 3+(j%3 if j<3 else (rng.randrange(1,3) if rng.randrange(100)==0 else 0))
            elif phase == 3:
                symbol = 6+rng.randrange(64)
            else:
                symbol = 70+rng.randrange(257)
            # Same timestamp, exact original order, distinct durations.
            note = f"[0,1,{symbol}]".encode("ascii")
            if i:
                out.write(b",")
            out.write(note)
            h.update(struct.pack("<II",0,len(note)))
            h.update(note)
            counts[phase] += 1
        out.write(b']}]}}')
    return h.hexdigest(),counts

def assess(path, n, expected, ghx, paged, validator, base, binary, multi):
    before = digest(path)
    validated = validator.validate(path,n)
    if validated["actual_notes"] != n or validated["record_sha256"] != expected:
        raise RuntimeError("native record mismatch")
    stats = {m: {"selected_blocks":0,"selected_notes":0,"payload_saved_bytes":0,
                 "tags":{str(t):{"blocks":0,"notes":0,"entropy_stream_bytes":0,
                                  "model_header_bytes":0,"dictionary_bytes":0,
                                  "unwrapped_body_bytes":0,"wire_bytes":0} for t in (40,41)}} for m in MODES}
    counts = {str(t):0 for t in (40,41)}
    ordered = hashlib.sha256()
    seen = 0
    with paged.PagedReader(path) as reader, ExitStack() as stack:
        if reader.base_revision != 4 or reader.revision not in (4,8):
            raise RuntimeError("unsupported comparison baseline")
        group = reader.grouped.width if reader.revision==8 else 0
        writers = {}
        for mode in MODES:
            sink = base.CountingSink()
            sink.write(ghx.HEADER.pack(b"GHX1",reader.revision))
            spool = paged.PageSpool(stack.enter_context(tempfile.TemporaryFile()),
                                    stack.enter_context(tempfile.TemporaryFile()),
                                    reader.page_rows,reader.indexed,True)
            writers[mode] = sink,spool
        for i in range(reader.block_count):
            codec,rows,size,checksum,payload = reader.block_payload(i)
            raw = reader.decode_payload(codec,payload,size)
            if ghx.digest(raw)!=checksum:
                raise RuntimeError("block checksum")
            ordered.update(raw);seen+=rows
            distinct = len(set(base.records(raw)))
            if sum(1 for _ in base.records(raw))!=rows:
                raise RuntimeError("block note count")
            choices = {}
            for module,eligible in ((binary,distinct==2),(multi,3<=distinct<=256)):
                options = module.candidates(raw)
                if bool(options)!=eligible:
                    raise RuntimeError("incorrect experimental eligibility")
                if not options:
                    continue
                tag = module.TAG
                counts[str(tag)] += 1
                wire,info = min(options,key=lambda pair:(len(pair[0]),pair[0]))
                if info["rows"]!=rows or module.decode(wire,size)!=raw or module.decode_independent(wire,size)!=raw:
                    raise RuntimeError("exact research inverse failed")
                if info["bits_per_id"]!=(distinct-1).bit_length():
                    raise RuntimeError("explicit symbol width mismatch")
                model = binary.HEAD.size if tag==40 else multi.HEAD.size+2*distinct*info["contexts"]
                stream = info["entropy_stream_bytes"]
                body = info["entropy_body_bytes"]
                dictionary = body-model-stream
                if dictionary<=0 or body!=model+stream+dictionary:
                    raise RuntimeError("dictionary accounting")
                choices[tag]=(wire,model,stream,body,dictionary)
            bounds=[str(v) for v in reader.temporal[i]] if reader.indexed else None
            for mode,tags in MODES.items():
                selected=codec;stored=payload
                eligible_choices=[(len(choices[t][0]),t) for t in tags if t in choices]
                if eligible_choices:
                    length,tag=min(eligible_choices)
                    if length<len(payload):
                        stored,model,stream,body,dictionary=choices[tag]
                        selected=tag
                        s=stats[mode];s["selected_blocks"]+=1;s["selected_notes"]+=rows
                        s["payload_saved_bytes"]+=len(payload)-length
                        b=s["tags"][str(tag)]
                        for k,v in (("blocks",1),("notes",rows),("entropy_stream_bytes",stream),
                                    ("model_header_bytes",model),("dictionary_bytes",dictionary),
                                    ("unwrapped_body_bytes",body),("wire_bytes",length)):
                            b[k]+=v
                sink,spool=writers[mode]
                spool.append(sink.tell(),bounds)
                paged.write_block(sink,selected,rows,size,checksum,stored,True)
        sizes={}
        for mode,(sink,spool) in writers.items():
            spool.finish(sink,reader.root_chart,reader.total,group_width=group)
            sizes[mode]=sink.tell()
    if seen!=n or ordered.hexdigest()!=expected or digest(path)!=before:
        raise RuntimeError("source changed or lost records")
    if stats["joint"]["selected_blocks"]!=stats["binary"]["selected_blocks"]+stats["multi"]["selected_blocks"]:
        raise RuntimeError("joint block accounting")
    if stats["joint"]["selected_notes"]!=stats["binary"]["selected_notes"]+stats["multi"]["selected_notes"]:
        raise RuntimeError("joint note accounting")
    if stats["joint"]["payload_saved_bytes"]!=stats["binary"]["payload_saved_bytes"]+stats["multi"]["payload_saved_bytes"]:
        raise RuntimeError("joint payload accounting")
    # Cross-check single-tag counts against upstream independent full counting.
    for mode,module in (("binary",binary),("multi",multi)):
        result=base.evaluate(path,n,candidate_fn=module.candidates,tag=module.TAG)
        if result["record_sha256"]!=expected or result["hypothetical_bytes"]!=sizes[mode] or result["published_archive"]:
            raise RuntimeError("single-tag whole-file accounting mismatch")
    actual=path.stat().st_size
    return {"actual_bytes":actual,"actual_bits_per_note":8*actual/n,"actual_sha256":before,
            "native_reserialization_bytes":sizes["native"],
            "native_reserialization_delta":sizes["native"]-actual,
            "hypothetical_bytes":sizes,"hypothetical_bits_per_note":{m:8*b/n for m,b in sizes.items()},
            "eligible_blocks_by_tag":counts,"selection":stats,
            "joint_saving_vs_actual_bytes":actual-sizes["joint"],
            "best_counted_bytes":min(actual,*sizes.values()),
            "record_sha256":expected,"production_candidate":False}

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--engine",required=True,type=Path)
    p.add_argument("--upstream",required=True,type=Path)
    p.add_argument("--out",required=True,type=Path)
    p.add_argument("--notes",type=int,default=30000)
    p.add_argument("--block-targets",nargs="+",type=int,default=[16384,65536])
    p.add_argument("--profiles",nargs="+",choices=("fast","balanced","max","absolute"),default=["fast","absolute"])
    a=p.parse_args()
    if not 10000<=a.notes<=100000 or any(not 1<=b<=8388608 for b in a.block_targets):
        p.error("invalid research budget")
    sys.path.insert(0,str(a.upstream.resolve()))
    import ghx
    import ghx_paged as paged
    import validate_paged as validator
    import record_dictionary_research as base
    import binary_symbol_entropy_research as binary
    import multisymbol_entropy_research as multi
    root=a.out.resolve();root.mkdir(parents=True)
    src=root/"source.json";expected,counts=fixture(src,a.notes)
    editor=a.engine.resolve()/"ghx-edit"
    report={"status":"incomplete","research_only":True,"notes":a.notes,"source_phase_counts":counts,"rows":[]}
    try:
        for target in a.block_targets:
            for profile in a.profiles:
                archive=root/f"{target}-{profile}.ghx"
                run(editor,"--max-notes",a.notes,src,"import-json",archive,
                    "--profile",profile,"--block-size",target,"--page-rows",16,
                    "--compact-blocks","--directory-groups",64,timeout=1800)
                export=root/"export.json"
                run(editor,"--max-notes",a.notes,archive,"export-json",export,timeout=900)
                if digest(src)!=digest(export):
                    raise RuntimeError("native export mismatch")
                export.unlink()
                row=assess(archive,a.notes,expected,ghx,paged,validator,base,binary,multi)
                row.update(block_target=target,profile=profile,notes=a.notes)
                report["rows"].append(row)
                print(json.dumps(row),flush=True)
                (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
                archive.unlink()
        if not any(all(row["eligible_blocks_by_tag"][str(t)]>0 for t in (40,41)) for row in report["rows"]):
            raise RuntimeError("fixture failed to exercise both tags in a single archive")
        report["best_actual_bytes"]=min(r["actual_bytes"] for r in report["rows"])
        report["best_counted_bytes"]=min(r["best_counted_bytes"] for r in report["rows"])
        report["status"]="passed"
    except Exception as exc:
        report["error"]=str(exc)
        raise
    finally:
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")

if __name__=="__main__":
    main()
