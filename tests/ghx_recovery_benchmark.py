#!/usr/bin/env python3
"""Measure GHX sealed-candidate recovery; all modes must return exact bytes.

Linux/GNU time. No privileged page-cache flushing: rotated mode order and
individual measurements are reported rather than claiming cold-cache timings.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import statistics
import struct
import subprocess
import threading
import time

from ghx_optimizer_benchmark import generate_mixed, sample_disk

def digest(path):
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()

def timed(args, run, interval):
    run.mkdir()
    rss, stdout, stderr = (run / name for name in ("rss.txt", "stdout.txt", "stderr.txt"))
    stop = threading.Event()
    peak = [0, 0]
    samples = 0
    errors = []
    def monitor():
        nonlocal samples
        try:
            while not stop.is_set():
                logical, allocated = sample_disk(run)
                peak[0] = max(peak[0], logical)
                peak[1] = max(peak[1], allocated)
                samples += 1
                stop.wait(interval)
        except Exception as exc:
            errors.append(str(exc))
    thread = threading.Thread(target=monitor)
    started = time.monotonic()
    thread.start()
    try:
        with stdout.open("wb") as out, stderr.open("wb") as err:
            result = subprocess.run(["/usr/bin/time", "-f", "%M", "-o", str(rss), *map(str, args)],
                                    stdout=out, stderr=err)
    finally:
        seconds = time.monotonic() - started
        stop.set()
        thread.join()
    if errors:
        raise RuntimeError("disk sampler: " + "; ".join(errors))
    if result.returncode:
        raise RuntimeError(stderr.read_text()[-4000:])
    logical, allocated = sample_disk(run)
    return {"seconds": seconds, "peak_rss_kib": int(rss.read_text().splitlines()[-1]),
            "sampled_peak_logical_bytes": max(peak[0], logical),
            "sampled_peak_allocated_bytes": max(peak[1], allocated),
            "disk_samples": samples + 1, "optimizer": json.loads(stdout.read_text())}

def recipes(work):
    paths = sorted(work.glob("candidate-*/recipe"), key=lambda p: int(p.parent.name.split("-")[-1]))
    rows = []
    for path in paths:
        data = path.read_bytes()
        if data[:8] != b"GXOD\x01\0\0\0" or hashlib.sha256(data[:-32]).digest() != data[-32:]:
            raise RuntimeError("invalid recipe")
        size, split = struct.unpack_from("<QQ", data, 8)
        if not 8 <= split <= size:
            raise RuntimeError("invalid recipe extent")
        pos = 32
        objects = []
        prefix = []
        for region, extent in enumerate((split - 8, size - split)):
            while extent:
                n = min(extent, 1048576)
                key = data[pos:pos+32]
                if len(key) != 32:
                    raise RuntimeError("truncated recipe")
                objects.append((key, n))
                if region == 0:
                    prefix.append((key, n))
                pos += 32
                extent -= n
        if pos != len(data) - 32:
            raise RuntimeError("recipe extent mismatch")
        rows.append((size, split, objects, prefix))
    if not rows:
        raise RuntimeError("no shared candidates")
    return rows

def oracle(rows, budget, policy, reuse_previous):
    cache = {}
    held = peak = hits = hit_bytes = bypasses = bypass_bytes = prefix_hits = prefix_bytes = 0
    previous = []
    for size, split, objects, prefix in rows:
        common = 0
        if reuse_previous:
            for a, b in zip(previous, prefix):
                if a != b:
                    break
                common += 1
                prefix_hits += 1
                prefix_bytes += a[1]
        previous = prefix
        offset = 8
        for i, (key, n) in enumerate(objects):
            if i < common or not budget:
                offset += n
                continue
            admit = (policy == "lru" or size - 8 <= budget or
                     (offset + n <= split and offset - 8 + n <= budget))
            if n <= budget and key in cache:
                if cache.pop(key) != n:
                    raise RuntimeError("object length mismatch")
                cache[key] = n
                hits += 1
                hit_bytes += n
            elif n > budget or not admit:
                bypasses += 1
                bypass_bytes += n
            else:
                while cache and (held + n > budget or len(cache) >= 4096):
                    held -= cache.pop(next(iter(cache)))
                cache[key] = n
                held += n
                peak = max(peak, held)
            offset += n
    return dict(zip(("checkpoint_restore_cache_hits", "checkpoint_restore_cache_hit_bytes",
                     "checkpoint_restore_cache_peak_bytes", "checkpoint_restore_cache_bypasses",
                     "checkpoint_restore_cache_bypass_bytes", "checkpoint_restore_prefix_hits",
                     "checkpoint_restore_prefix_bytes"),
                    (hits, hit_bytes, peak, bypasses, bypass_bytes, prefix_hits, prefix_bytes)))

def snapshot(work):
    # Outside measured regions; verify that no recovery mode modifies the
    # sealed workspace. Hash every regular file, including object payloads.
    return {str(p.relative_to(work)): (p.stat().st_size, digest(p))
            for p in sorted(work.rglob("*")) if p.is_file()}

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--bin", required=True, type=Path)
    p.add_argument("--out", required=True, type=Path)
    p.add_argument("--notes", type=int, default=100000)
    p.add_argument("--cache-bytes", type=int, default=1048576)
    p.add_argument("--repeats", type=int, default=3)
    p.add_argument("--workers", type=int, choices=range(1,5), default=2)
    p.add_argument("--sample-interval", type=float, default=0.1)
    a = p.parse_args()
    if not 0 < a.notes <= 2**64-1 or not 0 < a.cache_bytes <= 2**64-1 or a.repeats < 1 or not 0.02 <= a.sample_interval <= 10:
        p.error("invalid benchmark budget")
    root = a.out.resolve()
    root.mkdir(parents=True)
    source, workspace = root / "source.json", root / "workspace"
    binary = a.bin.resolve()
    report = {"status": "incomplete", "notes": a.notes, "cache_bytes": a.cache_bytes,
              "workers": a.workers, "platform": platform.platform(), "cpu_count": os.cpu_count(),
              "sample_interval_seconds": a.sample_interval, "runs": [],
              "disk_sampling_scope": "per-run output and temporary files, excludes persistent workspace",
              "filesystem_cache": "uncontrolled; rotated order, no flush"}
    try:
        if shutil.disk_usage(root).free < a.notes * 160 + (64 << 20):
            raise RuntimeError("insufficient free disk space")
        generate_mixed(source, a.notes)
        report["source_sha256"] = digest(source)
        report["source_bytes"] = source.stat().st_size
        grid = ["--block-sizes", "65536", "--page-targets", "4,16", "--section-targets", "1",
                "--group-targets", "0,16,64,256", "--profiles", "fast", "--train-models",
                "--workers", str(a.workers)]
        report["grid"] = grid
        common = [binary, "--max-notes", a.notes, "--index-mib", 16, "--cache-mib", 16, source, "optimize-json"]
        seed = root / "seed"
        expected = seed / "winner.ghx"
        report["seed"] = timed([*common, expected, *grid, "--checkpoint-workspace", workspace,
                                "--share-candidate-objects"], seed, a.sample_interval)
        seeded = report["seed"]["optimizer"]
        if not seeded["valid"] or seeded["notes"] != a.notes or seeded["candidates"] != 16:
            raise RuntimeError("seed grid mismatch")
        rows = recipes(workspace)
        if len(rows) != seeded["checkpoint_saved"]:
            raise RuntimeError("seed did not use only shared candidates")
        report["workspace_logical_bytes"], report["workspace_allocated_bytes"] = sample_disk(workspace)
        report["largest_candidate_bytes"] = max(r[0] for r in rows)
        report["archive_exceeds_cache"] = any(r[0]-8 > a.cache_bytes for r in rows)
        report["winner_sha256"] = digest(expected)
        before = snapshot(workspace)
        modes = {"uncached": (0, "lru", False), "lru": (a.cache_bytes, "lru", False),
                 "prefix_cache": (a.cache_bytes, "prefix", False),
                 "disk_prefix": (0, "prefix", True),
                 "combined": (a.cache_bytes, "prefix", True)}
        for repeat in range(a.repeats):
            names = list(modes)
            names = names[repeat % len(names):] + names[:repeat % len(names)]
            for mode in names:
                budget, policy, previous = modes[mode]
                run = root / f"{repeat}-{mode}"
                winner = run / "winner.ghx"
                options = ["--restore-object-cache-bytes", str(budget), "--restore-object-cache-policy", policy]
                if previous:
                    options += ["--restore-previous-prefix"]
                result = timed([*common, winner, *grid, "--checkpoint-workspace", workspace, *options],
                               run, a.sample_interval)
                stats = result["optimizer"]
                if not stats["valid"] or stats["notes"] != a.notes or stats["candidates"] != 16:
                    raise RuntimeError("recovery grid mismatch")
                if stats["checkpoint_saved"] or stats["compression_passes"] or stats["training_passes"]:
                    raise RuntimeError("unexpected recompression during recovery")
                if stats["checkpoint_object_candidates_restored"] != len(rows):
                    raise RuntimeError("incomplete shared recovery")
                for key, value in oracle(rows, budget, policy, previous).items():
                    if stats[key] != value:
                        raise RuntimeError(f"{mode}: {key} {stats[key]} != {value}")
                result.update(mode=mode, repeat=repeat, winner_sha256=digest(winner))
                if result["winner_sha256"] != report["winner_sha256"] or winner.stat().st_size != expected.stat().st_size:
                    raise RuntimeError("different winner bytes")
                exported = run / "export.json"
                subprocess.run([str(binary), "--max-notes", str(a.notes), str(winner), "export-json", str(exported)],
                               check=True, stdout=subprocess.DEVNULL)
                result["export_sha256"] = digest(exported)
                if result["export_sha256"] != report["source_sha256"]:
                    raise RuntimeError("export differs from original source")
                exported.unlink()
                winner.unlink()
                report["runs"].append(result)
                print(json.dumps(result), flush=True)
                (root / "report.json").write_text(json.dumps(report, indent=2) + "\n")
        if before != snapshot(workspace):
            raise RuntimeError("sealed workspace changed during recovery")
        metrics = ("seconds", "peak_rss_kib", "sampled_peak_logical_bytes", "sampled_peak_allocated_bytes")
        report["median"] = {m: {k: statistics.median(r[k] for r in report["runs"] if r["mode"] == m)
                                for k in metrics} for m in modes}
        report["speedup_vs_uncached"] = {m: report["median"]["uncached"]["seconds"] /
                                        report["median"][m]["seconds"] for m in modes}
        report["status"] = "passed"
    except Exception as exc:
        report["error"] = str(exc)
        raise
    finally:
        (root / "report.json").write_text(json.dumps(report, indent=2) + "\n")

if __name__ == "__main__":
    main()
