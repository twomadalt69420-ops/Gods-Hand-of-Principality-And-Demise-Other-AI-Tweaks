#!/usr/bin/env python3
"""Compare bounded direct multialphabet rANS against actual fork GHX.

No tag-41 archive is emitted. All eligible blocks use one symbol per note.
"""
import argparse
import hashlib
import json
from pathlib import Path
import random
import struct
import sys
import time

from ghx_research_gate import digest, run

CASES = ("singleton", "binary", "ternary_skewed", "uniform64", "context64", "uniform256", "alphabet257")

def fixture(path, count, case):
    rng = random.Random(938137)
    k = {"singleton":1,"binary":2,"ternary_skewed":3,"uniform64":64,
         "context64":64,"uniform256":256,"alphabet257":257}[case]
    frequencies = [0]*k
    ordered = hashlib.sha256()
    previous = 0
    with path.open("wb") as out:
        out.write(b'{"song":{"song":"multisymbol entropy","bpm":120,"keyCount":4,"notes":[{"mustHitSection":false,"sectionNotes":[')
        for i in range(count):
            if i < k:
                symbol = i
            elif case == "ternary_skewed":
                symbol = rng.randrange(1,3) if rng.randrange(100) == 0 else 0
            elif case == "context64":
                symbol = ((previous%4+1)%4)+4*rng.randrange(16)
            else:
                symbol = rng.randrange(k)
            previous = symbol
            # Constant time; exact note keys differ only in duration. All
            # records are individually present, with no synthetic repeats.
            note = f"[0,1,{symbol}]".encode("ascii")
            frequencies[symbol] += 1
            if i:
                out.write(b",")
            out.write(note)
            ordered.update(struct.pack("<II",0,len(note)))
            ordered.update(note)
        out.write(b']}]}}')
    return ordered.hexdigest(), frequencies

def evaluate(path, n, expected, entropy, reference, paged, validate_paged):
    before = digest(path)
    validated = validate_paged.validate(path,n)
    if validated["actual_notes"] != n or validated["record_sha256"] != expected:
        raise RuntimeError("baseline record mismatch")
    covered = eligible = replaced = replaced_rows = saved = explicit_bits = 0
    stream = body = wire_size = unwrapped_stream = unwrapped_body = 0
    rows_seen = 0
    alphabet_counts = {}
    ordered = hashlib.sha256()
    with paged.PagedReader(path) as reader:
        if reader.base_revision != 4 or reader.revision not in (4,8):
            raise RuntimeError("unexpected baseline revision")
        for i in range(reader.block_count):
            codec,rows,size,checksum,payload = reader.block_payload(i)
            raw = reader.decode_payload(codec,payload,size)
            if hashlib.sha256(raw).digest() != checksum:
                raise RuntimeError("block digest mismatch")
            ordered.update(raw)
            rows_seen += rows
            keys = {(section,note) for section,note in reference.records(raw)}
            k = len(keys)
            alphabet_counts[str(k)] = alphabet_counts.get(str(k),0)+1
            options = entropy.candidates(raw)
            if bool(options) != (3 <= k <= 256):
                raise RuntimeError("unexpected alphabet eligibility")
            if not options:
                continue
            wire,info = min(options,key=lambda pair:(len(pair[0]),pair[0]))
            plain,unwrapped = min((pair for pair in options if pair[1]["outer_codec"] == 0),
                                  key=lambda pair:(len(pair[0]),pair[0]))
            if (info["distinct"] != k or info["rows"] != rows or
                info["bits_per_id"] != (k-1).bit_length()):
                raise RuntimeError("explicit symbol accounting mismatch")
            for candidate in (wire,plain):
                if entropy.decode(candidate,size) != raw or entropy.decode_independent(candidate,size) != raw:
                    raise RuntimeError("research inverse mismatch")
            covered += rows
            eligible += 1
            stream += info["entropy_stream_bytes"]
            body += info["entropy_body_bytes"]
            wire_size += len(wire)
            unwrapped_stream += unwrapped["entropy_stream_bytes"]
            unwrapped_body += unwrapped["entropy_body_bytes"]
            if len(wire) < len(payload):
                replaced += 1
                replaced_rows += rows
                explicit_bits += rows*info["bits_per_id"]
                saved += len(payload)-len(wire)
    if rows_seen != n or ordered.hexdigest() != expected:
        raise RuntimeError("raw source identity mismatch")
    result = reference.evaluate(path,n,candidate_fn=entropy.candidates,tag=entropy.TAG)
    stats = result["stats"]
    if (result["notes"] != n or result["record_sha256"] != expected or result["published_archive"] or
        stats.get("eligible_blocks",0) != eligible or stats.get("replaced_blocks",0) != replaced or
        stats.get("payload_saved_bytes",0) != saved or stats.get("explicit_id_bits",0) != explicit_bits or
        digest(path) != before):
        raise RuntimeError("whole-file accounting mismatch")
    actual = path.stat().st_size
    hypothetical = result["hypothetical_bytes"]
    return dict(actual_ghx_bytes=actual,actual_sha256=before,actual_bits_per_note=8*actual/n,
                hypothetical_ghx_bytes=hypothetical,hypothetical_bits_per_note=8*hypothetical/n,
                hypothetical_saving_bytes=actual-hypothetical,record_sha256=expected,
                eligible_blocks=eligible,eligible_notes=covered,replaced_blocks=replaced,replaced_notes=replaced_rows,
                explicit_id_bits_replaced=explicit_bits,payload_saved_bytes=saved,
                alphabet_counts=alphabet_counts,entropy_stream_bytes=stream,entropy_body_bytes=body,
                research_wire_bytes=wire_size,unwrapped_entropy_stream_bytes=unwrapped_stream,
                unwrapped_entropy_body_bytes=unwrapped_body,
                unwrapped_stream_bits_per_note=8*unwrapped_stream/n if covered==n else None,
                unwrapped_body_bits_per_note=8*unwrapped_body/n if covered==n else None,
                wire_bits_per_eligible_note=8*wire_size/covered if covered else None,production_candidate=False)

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--engine",required=True,type=Path)
    p.add_argument("--upstream",required=True,type=Path)
    p.add_argument("--out",required=True,type=Path)
    p.add_argument("--notes",type=int,default=20000)
    p.add_argument("--cases",nargs="+",choices=CASES,default=CASES)
    p.add_argument("--profiles",nargs="+",choices=("fast","balanced","max","absolute"),default=["absolute"])
    p.add_argument("--block-targets",nargs="+",type=int,default=[8388608])
    a = p.parse_args()
    if not 257 <= a.notes <= 100000 or any(not 1 <= b <= 8388608 for b in a.block_targets):
        p.error("invalid research budget")
    sys.path.insert(0,str(a.upstream.resolve()))
    import ghx_paged as paged
    import validate_paged
    import record_dictionary_research as reference
    import multisymbol_entropy_research as entropy
    root = a.out.resolve()
    root.mkdir(parents=True)
    editor = a.engine.resolve()/"ghx-edit"
    n = a.notes
    report = {"status":"incomplete","research_only":True,"notes":n,"rows":[],"summaries":[]}
    try:
        for case in a.cases:
            folder = root/case
            folder.mkdir()
            source = folder/"source.json"
            expected,frequencies = fixture(source,n,case)
            rows = []
            for target in a.block_targets:
                for profile in a.profiles:
                    plain = folder/f"{target}-{profile}.ghx"
                    grouped = folder/f"{target}-{profile}-group.ghx"
                    started = time.perf_counter()
                    run(editor,"--max-notes",n,source,"import-json",plain,
                        "--profile",profile,"--block-size",target,"--page-rows",16,
                        "--compact-blocks",timeout=1800)
                    run(editor,"--max-notes",n,plain,"reframe-groups",grouped,
                        "--directory-groups",64,timeout=900)
                    pack_seconds = time.perf_counter()-started
                    for layout,path in (("plain",plain),("grouped",grouped)):
                        export = folder/"export.json"
                        run(editor,"--max-notes",n,path,"export-json",export,timeout=900)
                        if digest(source) != digest(export):
                            raise RuntimeError("native export mismatch")
                        export.unlink()
                        start = time.perf_counter()
                        row = evaluate(path,n,expected,entropy,reference,paged,validate_paged)
                        if case in ("singleton","binary") and row["eligible_blocks"]:
                            raise RuntimeError("invalid alphabet control")
                        # 257 distinct keys in one block must be ineligible,
                        # but smaller blocks can independently have fewer keys.
                        if case=="alphabet257" and target==8388608 and row["alphabet_counts"]!={"257":1}:
                            raise RuntimeError("257-key control not contained in one block")
                        row.update(case=case,profile=profile,layout=layout,block_target=target,
                                   notes=n,source_symbol_counts=frequencies,pack_seconds=pack_seconds,
                                   research_seconds=time.perf_counter()-start)
                        rows.append(row)
                        report["rows"].append(row)
                        print(json.dumps(row),flush=True)
                        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
                    plain.unlink()
                    grouped.unlink()
            native = min(r["actual_ghx_bytes"] for r in rows)
            hypothetical = min(r["hypothetical_ghx_bytes"] for r in rows)
            summary = dict(case=case,notes=n,best_native_bytes=native,best_hypothetical_bytes=hypothetical,
                           native_bits_per_note=8*native/n,hypothetical_bits_per_note=8*hypothetical/n,
                           hypothetical_saving_vs_best_native_bytes=native-hypothetical,
                           record_sha256=expected,production_candidate=False)
            report["summaries"].append(summary)
            print(json.dumps({"summary":summary}),flush=True)
        report["status"]="passed"
    except Exception as exc:
        report["error"]=str(exc)
        raise
    finally:
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")

if __name__=="__main__":
    main()
