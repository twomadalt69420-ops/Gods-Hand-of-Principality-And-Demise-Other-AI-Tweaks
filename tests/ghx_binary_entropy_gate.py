#!/usr/bin/env python3
"""Measure direct binary entropy on actual fork archives; never emit tag 40."""
import argparse
import hashlib
import json
from pathlib import Path
import random
import struct
import sys
import time

from ghx_research_gate import digest, run

CASES = ("singleton", "alternating", "sparse", "bursty", "random", "three_keys")
KEYS = (b"[0,1,0]", b"[0,2,0]", b"[0,3,0]")

def fixture(path, count, case):
    rng = random.Random(938137)
    ordered = hashlib.sha256()
    frequencies = [0, 0, 0]
    with path.open("wb") as out:
        out.write(b'{"song":{"song":"binary entropy","bpm":120,"keyCount":4,"notes":[{"mustHitSection":false,"sectionNotes":[')
        for i in range(count):
            if case == "singleton":
                symbol = 0
            elif case == "alternating":
                symbol = i % 2
            elif case == "sparse":
                symbol = int(i % 997 == 996)
            elif case == "bursty":
                symbol = int(i % 257 >= 241)
            elif case == "random":
                symbol = rng.getrandbits(1)
            else:
                symbol = i % 3
            note = KEYS[symbol]
            frequencies[symbol] += 1
            if i:
                out.write(b",")
            out.write(note)
            ordered.update(struct.pack("<II", 0, len(note)))
            ordered.update(note)
        out.write(b']}]}}')
    return ordered.hexdigest(), frequencies

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--engine", required=True, type=Path)
    p.add_argument("--upstream", required=True, type=Path)
    p.add_argument("--out", required=True, type=Path)
    p.add_argument("--notes", type=int, default=20000)
    p.add_argument("--profiles", nargs="+", choices=("fast","balanced","max","absolute"), default=["fast","balanced"])
    p.add_argument("--block-targets", nargs="+", type=int, default=[65536,8388608])
    a = p.parse_args()
    if not 1000 <= a.notes <= 100000 or any(not 1 <= b <= 8388608 for b in a.block_targets):
        p.error("invalid research budget")
    sys.path.insert(0, str(a.upstream.resolve()))
    import ghx_paged as paged
    import validate_paged
    import record_dictionary_research as reference
    import binary_symbol_entropy_research as binary
    root = a.out.resolve()
    root.mkdir(parents=True)
    editor = a.engine.resolve() / "ghx-edit"
    n = a.notes
    report = {"status":"incomplete","research_only":True,"notes":n,"rows":[]}
    try:
        for case in CASES:
            folder = root / case
            folder.mkdir()
            source = folder / "source.json"
            expected, frequencies = fixture(source,n,case)
            for target in a.block_targets:
                for profile in a.profiles:
                    archive = folder / f"{target}-{profile}.ghx"
                    run(editor,"--max-notes",n,source,"import-json",archive,
                        "--profile",profile,"--block-size",target,"--page-rows",16,
                        "--compact-blocks","--directory-groups",64,timeout=900)
                    before = digest(archive)
                    validated = validate_paged.validate(archive,n)
                    if validated["actual_notes"] != n or validated["record_sha256"] != expected:
                        raise RuntimeError("baseline record mismatch")
                    export = folder / "export.json"
                    run(editor,"--max-notes",n,archive,"export-json",export)
                    if digest(source) != digest(export):
                        raise RuntimeError("native export mismatch")
                    export.unlink()
                    # Independent accounting of all actual raw blocks. Distinguish
                    # explicit IDs, entropy stream, model/body and complete archive.
                    eligible = eligible_rows = stream_bytes = body_bytes = wire_bytes = 0
                    replaced = replaced_rows = saved_payload = 0
                    seen = 0
                    start = time.perf_counter()
                    with paged.PagedReader(archive) as reader:
                        if (reader.revision,reader.base_revision,reader.grouped.width) != (8,4,64):
                            raise RuntimeError("unexpected baseline layout")
                        for i in range(reader.block_count):
                            codec,rows,size,checksum,payload = reader.block_payload(i)
                            raw = reader.decode_payload(codec,payload,size)
                            if hashlib.sha256(raw).digest() != checksum:
                                raise RuntimeError("raw block digest mismatch")
                            seen += rows
                            options = binary.candidates(raw)
                            if not options:
                                continue
                            wire,info = min(options,key=lambda pair:(len(pair[0]),pair[0]))
                            if info["rows"] != rows or info["bits_per_id"] != 1:
                                raise RuntimeError("missing explicit symbol")
                            if binary.decode(wire,size) != raw or binary.decode_independent(wire,size) != raw:
                                raise RuntimeError("research inverse mismatch")
                            eligible += 1
                            eligible_rows += rows
                            stream_bytes += info["entropy_stream_bytes"]
                            body_bytes += info["entropy_body_bytes"]
                            wire_bytes += len(wire)
                            if len(wire) < len(payload):
                                replaced += 1
                                replaced_rows += rows
                                saved_payload += len(payload)-len(wire)
                    if seen != n or (case == "singleton" and eligible):
                        raise RuntimeError("explicit record or singleton constraint mismatch")
                    result = reference.evaluate(archive,n,candidate_fn=binary.candidates,tag=binary.TAG)
                    stats = result["stats"]
                    if (result["notes"] != n or result["record_sha256"] != expected or result["published_archive"] or
                        stats.get("eligible_blocks",0) != eligible or stats.get("replaced_blocks",0) != replaced or
                        stats.get("payload_saved_bytes",0) != saved_payload or stats.get("explicit_id_bits",0) != replaced_rows or
                        digest(archive) != before):
                        raise RuntimeError("whole-file accounting mismatch")
                    actual = archive.stat().st_size
                    hypothetical = result["hypothetical_bytes"]
                    row = {"case":case,"profile":profile,"block_target":target,"notes":n,
                           "source_symbol_counts":frequencies,"record_sha256":expected,"actual_sha256":before,
                           "actual_ghx_bytes":actual,"actual_bits_per_note":8*actual/n,
                           "hypothetical_ghx_bytes":hypothetical,"hypothetical_bits_per_note":8*hypothetical/n,
                           "hypothetical_saving_bytes":actual-hypothetical,
                           "eligible_blocks":eligible,"eligible_notes":eligible_rows,
                           "replaced_blocks":replaced,"replaced_notes":replaced_rows,
                           "payload_saved_bytes":saved_payload,"entropy_stream_bytes":stream_bytes,
                           "entropy_body_bytes":body_bytes,"research_wire_bytes":wire_bytes,
                           "entropy_stream_bits_per_eligible_note":8*stream_bytes/eligible_rows if eligible_rows else None,
                           "entropy_body_bits_per_eligible_note":8*body_bytes/eligible_rows if eligible_rows else None,
                           "research_wire_bits_per_eligible_note":8*wire_bytes/eligible_rows if eligible_rows else None,
                           "seconds":time.perf_counter()-start,"production_candidate":False}
                    report["rows"].append(row)
                    print(json.dumps(row),flush=True)
                    (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")
        report["status"]="passed"
    except Exception as exc:
        report["error"]=str(exc)
        raise
    finally:
        (root/"report.json").write_text(json.dumps(report,indent=2)+"\n")

if __name__ == "__main__":
    main()
