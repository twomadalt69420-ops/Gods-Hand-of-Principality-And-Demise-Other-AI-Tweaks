"""Compare exact queued and streaming event traces with a dense fixture."""
import argparse
import json
from pathlib import Path
import subprocess
from ghx_fixtures import archive

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--notes", type=int, default=100000)
    args = parser.parse_args()
    if not 1 <= args.notes <= 1000000:
        parser.error("benchmark requires 1..1000000 notes")
    args.out.mkdir(parents=True, exist_ok=False)
    chart = args.out / "coincident.ghx"
    # All notes in player section, same lane/time and sustain duration.
    # Independent fixture writer emits every individual raw record.
    archive(chart, [(0, [100, 0, 1000]) for _ in range(args.notes)],
            indexed=True, compact=True, chunk=4096)
    report = {"notes": args.notes, "status": "incomplete", "modes": {}}
    try:
        for mode in ("queued", "streamed"):
            rss = args.out / (mode + ".rss")
            command = ["/usr/bin/time", "-f", "%M", "-o", str(rss), str(args.bin),
                       str(chart), "--max-active", str(args.notes), "--event-digest"]
            if mode == "streamed":
                command.append("--stream-events")
            result = subprocess.run(command, capture_output=True, text=True, check=True)
            data = json.loads(result.stdout)
            data["peak_rss_kib"] = int(rss.read_text().strip())
            report["modes"][mode] = data
            print(json.dumps({"mode": mode, **data}), flush=True)
            assert data["verified_notes"] == data["loaded_notes"] == args.notes
            assert data["individual_events"] == 2 * args.notes
            assert int(data["judged"]) == args.notes and int(data["misses"]) == 0
            assert data["peak_queued_events"] == (args.notes if mode == "queued" else 0)
        q, s = report["modes"]["queued"], report["modes"]["streamed"]
        for key in ("event_sha256", "individual_events", "score", "judged", "misses",
                    "opponent_hits", "peak_active_notes"):
            assert q[key] == s[key], f"{key} mismatch"
        assert len(q["event_sha256"]) == 64
        report["status"] = "passed"
    finally:
        (args.out / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

if __name__ == "__main__":
    main()
