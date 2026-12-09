"""Measure admission-only paths on the same immutable GHX archive."""
import argparse
import hashlib
import json
from pathlib import Path
import statistics
import subprocess

def digest(path):
    h = hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()

def main():
    p = argparse.ArgumentParser(description=__doc__)
    for name in ("baseline", "current", "archive", "output"):
        p.add_argument("--" + name, type=Path, required=True)
    p.add_argument("--notes", type=int, required=True)
    a = p.parse_args()
    a.output.mkdir(parents=True, exist_ok=True)
    before = digest(a.archive)
    report = {"notes": a.notes, "archive_sha256": before, "status": "incomplete",
              "runs": {"baseline": [], "current": []}}
    try:
        # Alternate order to reduce systematic page-cache and warm-up bias.
        for pair in (("baseline", "current"), ("current", "baseline"), ("baseline", "current")):
            for name in pair:
                rss = a.output / "rss.txt"
                cmd = ["/usr/bin/time", "-f", "%M", "-o", str(rss),
                       str(getattr(a, name).resolve()), str(a.archive.resolve()),
                       "--admission-only", "--max-notes", str(a.notes),
                       "--gameplay-index-bytes", "0", "--verify-ordinals"]
                raw = subprocess.check_output(cmd, text=True)
                result = json.loads(raw)
                result["peak_rss_kib"] = int(rss.read_text().strip())
                assert result["verified_notes"] == a.notes and result["disk_backed"]
                assert result["verified_ordinals"] == sorted({0, a.notes-1} |
                    {i for i in (2**32-2, 2**32-1, 2**32) if i<a.notes})
                report["runs"][name].append(result)
                print(json.dumps({"version": name, **result}), flush=True)
        assert before == digest(a.archive)
        assert len({r["index_pages"] for runs in report["runs"].values() for r in runs}) == 1
        report["median_seconds"] = {name: statistics.median(r["index_seconds"] for r in runs)
                                    for name, runs in report["runs"].items()}
        report["speedup"] = report["median_seconds"]["baseline"] / report["median_seconds"]["current"]
        report["status"] = "passed"
        print(json.dumps({"median_seconds": report["median_seconds"], "speedup": report["speedup"]}), flush=True)
    finally:
        (a.output / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

if __name__ == "__main__":
    main()
