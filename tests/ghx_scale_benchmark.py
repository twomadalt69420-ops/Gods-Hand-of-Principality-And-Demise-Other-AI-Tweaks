#!/usr/bin/env python3
"""Linux benchmark of explicit-note GHX conversion and editor operations.
Run in a fresh directory; never infer throughput from an unfinished stage.
GNU time measures the native child process peak RSS, in KiB.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import struct
import subprocess
import time

SECTION = 65536
GROUP = 128
PAGE = 511

def generate(path, count, edited=False):
    # Every note is physically written, including identical coincident notes.
    # No note multiplier, no compressed logical generator in the chart.
    with path.open("wb", buffering=1 << 20) as out:
        out.write(b'{"song":{"song":"GHX scale","bpm":120,"keyCount":4,"offset":0,"notes":[')
        for start in range(0, count, SECTION):
            if start:
                out.write(b',')
            out.write(b'{"mustHitSection":false,"sectionNotes":[')
            end = min(start + SECTION, count)
            for i in range(start, end):
                if i != start:
                    out.write(b',')
                if i == 0 and edited:
                    note = b'[0.000000000000000000001,0,0,"Benchmark edit"]'
                else:
                    # Each group has 16 physically identical copies per lane.
                    note = f'[{(i//GROUP)*10},{i%8},0]'.encode("ascii")
                out.write(note)
            out.write(b']}')
        out.write(b']}}')

def digest(path):
    h = hashlib.sha256()
    with path.open("rb") as src:
        for chunk in iter(lambda: src.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()

def run(stage, args, folder, stages):
    rss = folder / (stage + ".rss")
    started = time.monotonic()
    p = subprocess.run(["/usr/bin/time", "-f", "%M", "-o", str(rss), *map(str, args)],
                       capture_output=True, text=True)
    elapsed = time.monotonic() - started
    record = {"seconds": elapsed, "returncode": p.returncode,
              "peak_rss_kib": int(rss.read_text().splitlines()[-1]),
              "stdout": p.stdout.strip(), "stderr": p.stderr.strip()}
    stages[stage] = record
    print(json.dumps({"stage": stage, **record}), flush=True)
    if p.returncode:
        raise RuntimeError(f"{stage} failed: {p.stderr}")
    return record

def benchmark(binary, folder, count, profile, block_size, index_mib, cache_mib, page_rows, discard_json, gameplay_admission):
    folder.mkdir()
    stages = {}
    report = {"notes": count, "profile": profile, "block_size": block_size,
              "platform": platform.platform(), "cpu_count": os.cpu_count(),
              "index_mib": index_mib, "cache_mib": cache_mib, "page_rows": page_rows,
              "discard_json": discard_json, "gameplay_admission": gameplay_admission,
              "stages": stages, "status": "incomplete"}
    try:
        # Conservative free-space guard, including the native temporary outputs.
        free = shutil.disk_usage(folder).free
        if free < count * (64 if discard_json else 160) + (64 << 20):
            raise RuntimeError("insufficient free disk space for benchmark")
        source, archive = folder / "source.json", folder / "chart.ghx"
        exported, edited = folder / "export.json", folder / "edited.json"
        expected = folder / "expected.json"
        started = time.monotonic()
        generate(source, count)
        report["generation_seconds"] = time.monotonic() - started
        report["source_bytes"] = source.stat().st_size
        report["source_sha256"] = digest(source)
        editor = binary / "ghx-edit"
        page = binary / "ghx-pages"
        admission = [editor, "--max-notes", count, "--index-mib", index_mib, "--cache-mib", cache_mib]
        run("import", [*admission, source, "import-json", archive,
                       "--profile", profile, "--block-size", block_size, "--page-rows", page_rows], folder, stages)
        with archive.open("rb") as src:
            magic, revision = struct.unpack("<4sI", src.read(8))
        if magic != b"GHX1" or revision != (3 if page_rows else 2):
            raise RuntimeError("archive revision mismatch")
        report["revision"] = revision
        report["ghx_bytes"] = archive.stat().st_size
        report["compression_ratio"] = report["source_bytes"] / report["ghx_bytes"]
        print(json.dumps({k:report[k] for k in ("notes","revision","source_bytes","ghx_bytes","compression_ratio")}),flush=True)
        if discard_json:source.unlink()
        # Dense page and full-chart traversal distinguish query from admission.
        for stage, begin, end, expected_count in [
            ("dense_query", 0, 1, min(count, GROUP)),
            ("full_query", 0, ((count-1)//GROUP)*10+1, count),
        ]:
            r = run(stage, [page, archive, begin, end, "--page-records", PAGE,
                            "--max-notes", count, "--index-mib", index_mib, "--cache-mib", cache_mib], folder, stages)
            stats = json.loads(r["stdout"])
            if stats["matched"] != expected_count or stats["verified_notes"] != count:
                raise RuntimeError("query count mismatch")
            if stats["peak_page_records"] > PAGE or stats["peak_page_raw_bytes"] > 8 << 20:
                raise RuntimeError("page budget exceeded")
            r["query"] = stats
        if gameplay_admission:
            r = run("gameplay_admission", [binary / "ghx-paged-play", archive,
                    "--admission-only", "--max-notes", count, "--page-records", 8192,
                    "--gameplay-index-bytes", 0], folder, stages)
            stats = json.loads(r["stdout"])
            if stats["verified_notes"] != count or not stats["disk_backed"]:
                raise RuntimeError("disk gameplay admission mismatch")
            r["gameplay"] = stats
        run("export", [*admission, archive, "export-json", exported], folder, stages)
        if digest(exported) != report["source_sha256"]:
            raise RuntimeError("canonical source/export byte digest mismatch")
        if discard_json:exported.unlink()
        ops = folder / "ops.txt"
        ops.write_text('replace 0 0 [0.000000000000000000001,0,0,"Benchmark edit"]\n', encoding="utf-8")
        run("edited_export", [*admission, archive, "apply", ops, edited], folder, stages)
        generate(expected, count, edited=True)
        expected_digest = digest(expected)
        report["edited_sha256"] = expected_digest
        if digest(edited) != expected_digest:
            raise RuntimeError("edited export differs from independent expected chart")
        if discard_json:edited.unlink();expected.unlink()
        changed = folder / "edited.ghx"
        r = run("incremental_save", [*admission, archive, "apply", ops, changed, "--reuse-blocks",
                                      "--profile", profile, "--block-size", block_size, "--page-rows", page_rows], folder, stages)
        stats = json.loads(r["stdout"])
        if stats["written"] != count or stats["replaced"] != 1:
            raise RuntimeError("incremental count mismatch")
        r["save"] = stats
        reexport = folder / "edited-reexport.json"
        run("incremental_verify", [*admission, changed, "export-json", reexport], folder, stages)
        if digest(reexport) != expected_digest:
            raise RuntimeError("incremental archive differs from expected chart")
        if discard_json:reexport.unlink()
        report["status"] = "passed"
    finally:
        (folder / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return report

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--bin", required=True, type=Path)
    p.add_argument("--out", required=True, type=Path)
    p.add_argument("--notes", nargs="+", type=int, default=[100000, 1000000])
    p.add_argument("--profile", choices=["fast", "balanced", "max", "absolute"], default="fast")
    p.add_argument("--block-size", type=int, default=1 << 20)
    p.add_argument("--page-rows", type=int, default=0)
    p.add_argument("--discard-json", action="store_true", help="remove generated JSON intermediates after hashing")
    p.add_argument("--gameplay-admission", action="store_true", help="test full gameplay admission with disk-backed fingerprint index")
    p.add_argument("--index-mib", type=int, default=64)
    p.add_argument("--cache-mib", type=int, default=32)
    a = p.parse_args()
    if not Path("/usr/bin/time").is_file():
        p.error("GNU time is required")
    if any(n <= 0 or n > 2**64-1 for n in a.notes) or min(a.block_size, a.index_mib, a.cache_mib) <= 0 or not 0 <= a.page_rows <= 4096:
        p.error("positive note counts and block size required")
    a.out.mkdir(parents=True, exist_ok=True)
    reports = []
    for n in a.notes:
        reports.append(benchmark(a.bin.resolve(), a.out.resolve() / f"n{n}", n, a.profile, a.block_size, a.index_mib, a.cache_mib, a.page_rows, a.discard_json, a.gameplay_admission))
    (a.out / "summary.json").write_text(json.dumps(reports, indent=2) + "\n", encoding="utf-8")

if __name__ == "__main__":
    main()
