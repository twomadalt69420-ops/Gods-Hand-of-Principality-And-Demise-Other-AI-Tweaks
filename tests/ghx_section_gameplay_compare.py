"""Compare exact headless judgment traces across flat and paged metadata."""
import argparse
import json
from pathlib import Path
import subprocess

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--bin", type=Path, required=True)
    p.add_argument("--fixtures", type=Path, required=True)
    a = p.parse_args()
    pairs = [("rev5.ghx", "songs/ghx-sections/ghx-sections.ghx"),
             ("rev5-entropy.ghx", "rev7.ghx"),
             ("mapping-rich.ghx", "mapping-rich-rev6.ghx")]
    for left,right in pairs:
        results = []
        for name in (left,right):
            cmd = [str(a.bin.resolve()), str((a.fixtures/name).resolve()),
                   "--page-records", "2", "--event-digest", "--stream-events",
                   "--gameplay-index-bytes", "0", "--section-metadata-mib", "1"]
            data = json.loads(subprocess.check_output(cmd,text=True))
            assert data["verified_notes"] == data["loaded_notes"]
            assert data["peak_queued_events"] == 0
            assert len(data["event_sha256"]) == 64
            results.append(data)
        for key in ("verified_notes","loaded_notes","score","judged","misses",
                    "opponent_hits","individual_events","event_sha256"):
            assert results[0][key] == results[1][key], (left,right,key,results)
        print(json.dumps({"flat":left,"paged":right,"notes":results[0]["verified_notes"],
                          "events":results[0]["individual_events"],"sha256":results[0]["event_sha256"]}),flush=True)

if __name__ == "__main__":
    main()
