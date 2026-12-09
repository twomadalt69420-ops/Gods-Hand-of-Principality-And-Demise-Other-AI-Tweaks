#!/usr/bin/env python3
"""Measure exact optimizer equivalence and resource costs on Linux.
Temporary storage peaks are sampled, not guaranteed upper bounds.
GNU time reports the native child process peak RSS in KiB.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import random
import shutil
import subprocess
import threading
import time

from ghx_scale_benchmark import generate, digest

MODES = {
    "reference": ["--no-reuse"],
    "block_reuse": ["--no-source-cache"],
    "full_reuse": [],
}

def generate_mixed(path, count):
    rng = random.Random(47485843)
    with path.open("wb", buffering=1 << 20) as out:
        out.write(b'{"song":{"song":"GHX mixed","bpm":120,"keyCount":4,"offset":0,"notes":[')
        for start in range(0, count, 4096):
            if start:
                out.write(b',')
            out.write(b'{"mustHitSection":false,"sectionNotes":[')
            for i in range(start, min(start + 4096, count)):
                if i != start:
                    out.write(b',')
                # Monotone timestamps with coincident duplicates, irregular
                # lanes/durations and lexical note types. One array per note.
                t = (i // 4) * 7
                lane, hold = rng.randrange(8), rng.choice((0, 0, 25, 100, 250))
                note = f'[{t},{lane},{hold},"Alt Animation"]' if i % 31 == 0 else f'[{t},{lane},{hold}]'
                out.write(note.encode("ascii"))
            out.write(b']}')
        out.write(b']}}')

def sample_disk(folder):
    # Unique inodes avoid counting hard-linked winners/baselines twice.
    # st_size is logical bytes; st_blocks*512 is allocated disk bytes.
    seen = set()
    logical = allocated = 0
    for root, dirs, names in os.walk(folder):
        for name in names:
            try:
                st = os.stat(os.path.join(root, name), follow_symlinks=False)
            except FileNotFoundError:
                continue
            key = st.st_dev, st.st_ino
            if key in seen:
                continue
            seen.add(key)
            logical += st.st_size
            allocated += st.st_blocks * 512
    return logical, allocated

def timed(args, folder, interval):
    folder.mkdir()
    rss, stdout, stderr = (folder / n for n in ("rss.txt", "stdout.txt", "stderr.txt"))
    stop = threading.Event()
    peak = [0, 0]
    samples = [0]
    errors = []
    def monitor():
        try:
            while not stop.is_set():
                logical, allocated = sample_disk(folder)
                peak[0] = max(peak[0], logical)
                peak[1] = max(peak[1], allocated)
                samples[0] += 1
                stop.wait(interval)
        except Exception as exc:
            errors.append(str(exc))
    thread = threading.Thread(target=monitor)
    started = time.monotonic()
    thread.start()
    try:
        with stdout.open("wb") as out, stderr.open("wb") as err:
            completed = subprocess.run(["/usr/bin/time", "-f", "%M", "-o", str(rss), *map(str, args)],
                                       stdout=out, stderr=err)
    finally:
        elapsed = time.monotonic() - started
        stop.set()
        thread.join()
    logical, allocated = sample_disk(folder)
    if errors:
        raise RuntimeError("disk sampler: " + "; ".join(errors))
    record = {"seconds": elapsed, "returncode": completed.returncode,
              "peak_rss_kib": int(rss.read_text().splitlines()[-1]),
              "sampled_peak_logical_bytes": max(peak[0], logical),
              "sampled_peak_allocated_bytes": max(peak[1], allocated),
              "disk_samples": samples[0] + 1, "sample_interval_seconds": interval}
    if completed.returncode:
        raise RuntimeError(f"optimizer failed: {stderr.read_text()[-4000:]}")
    record["optimizer"] = json.loads(stdout.read_text())
    return record

def benchmark(binary, folder, count, pattern, profile, workers, interval, repeats):
    folder.mkdir(parents=True)
    source = folder / "source.json"
    report = {"notes": count, "pattern": pattern, "profile": profile, "workers": workers,
              "platform": platform.platform(), "cpu_count": os.cpu_count(),
              "status": "incomplete", "runs": []}
    try:
        if shutil.disk_usage(folder).free < count * 160 + (64 << 20):
            raise RuntimeError("insufficient free disk space")
        (generate if pattern == "dense" else generate_mixed)(source, count)
        report["source_bytes"] = source.stat().st_size
        report["source_sha256"] = digest(source)
        admission = [binary, "--max-notes", count, "--index-mib", 16, "--cache-mib", 16]
        grid = ["--block-sizes", "65536,262144", "--page-targets", "1,16",
                "--section-targets", "0,4", "--group-targets", "0,16",
                "--profiles", profile, "--train-models", "--workers", str(workers)]
        report["grid"] = grid
        expected_hash = None
        for repeat in range(repeats):
            # Rotate ordering so no mode always benefits from warm filesystem cache.
            names = list(MODES)
            names = names[repeat % len(names):] + names[:repeat % len(names)]
            for mode in names:
                work = folder / f"{repeat}-{mode}"
                destination = work / "winner.ghx"
                r = timed([*admission, source, "optimize-json", destination, *grid, *MODES[mode]],
                          work, interval)
                r.update(mode=mode, repeat=repeat, winner_sha256=digest(destination))
                report["runs"].append(r)
                stats = r["optimizer"]
                # 2 block sizes * 2 page widths * 2 section widths
                # * 2 training choices * 2 group widths = 32 candidates.
                if stats["notes"] != count or stats["candidates"] != 32 or stats["bytes"] != destination.stat().st_size:
                    raise RuntimeError("optimizer grid or note count mismatch")
                expected = {
                    "reference": (16, 0, 8, 0, 16, 51),
                    "block_reuse": (2, 14, 2, 6, 16, 51),
                    "full_reuse": (2, 14, 2, 6, 3, 3),
                }[mode]
                keys = ("compression_passes", "reused_layouts", "training_passes",
                        "reused_trained_layouts", "source_parse_passes", "source_hash_passes")
                if tuple(stats[k] for k in keys) != expected:
                    raise RuntimeError(f"{mode}: unexpected reuse metrics {stats}")
                if expected_hash is None:
                    expected_hash = r["winner_sha256"]
                elif r["winner_sha256"] != expected_hash:
                    raise RuntimeError("optimizer modes produced different winner bytes")
                exported = work / "verify.json"
                subprocess.run([*map(str, admission), str(destination), "export-json", str(exported)],
                               check=True, stdout=subprocess.DEVNULL)
                r["export_sha256"] = digest(exported)
                if r["export_sha256"] != report["source_sha256"]:
                    raise RuntimeError("winner export differs from independent source")
                exported.unlink()
                destination.unlink()
                print(json.dumps(r), flush=True)
                (folder / "report.json").write_text(json.dumps(report, indent=2) + "\n")
        import statistics
        medians = {}
        for mode in MODES:
            rows = [r for r in report["runs"] if r["mode"] == mode]
            medians[mode] = {k: statistics.median(r[k] for r in rows) for k in
                             ("seconds", "peak_rss_kib", "sampled_peak_logical_bytes", "sampled_peak_allocated_bytes")}
        report["median"] = medians
        report["speedup_vs_reference"] = {m: medians["reference"]["seconds"] / medians[m]["seconds"] for m in MODES}
        report["winner_sha256"] = expected_hash
        report["status"] = "passed"
    except Exception as exc:
        report["error"] = str(exc)
        raise
    finally:
        (folder / "report.json").write_text(json.dumps(report, indent=2) + "\n")
    return report

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--bin", required=True, type=Path, help="ghx-edit executable")
    p.add_argument("--out", required=True, type=Path)
    p.add_argument("--notes", type=int, nargs="+", default=[100000])
    p.add_argument("--patterns", nargs="+", choices=["dense", "mixed"], default=["dense", "mixed"])
    p.add_argument("--profile", choices=["fast", "balanced", "max", "absolute"], default="fast")
    p.add_argument("--workers", type=int, choices=range(1,5), default=2)
    p.add_argument("--repeats", type=int, default=1)
    p.add_argument("--sample-interval", type=float, default=0.1)
    a = p.parse_args()
    if any(n <= 0 or n > 2**64-1 for n in a.notes) or a.repeats <= 0 or not 0.02 <= a.sample_interval <= 10:
        p.error("invalid benchmark budget")
    if not Path("/usr/bin/time").is_file():
        p.error("GNU time required")
    a.out.mkdir(parents=True, exist_ok=True)
    reports = []
    for n in a.notes:
        for pattern in a.patterns:
            reports.append(benchmark(a.bin.resolve(), a.out.resolve()/f"{pattern}-{n}", n,
                                     pattern, a.profile, a.workers, a.sample_interval, a.repeats))
    (a.out / "summary.json").write_text(json.dumps(reports, indent=2) + "\n")

if __name__ == "__main__":
    main()
