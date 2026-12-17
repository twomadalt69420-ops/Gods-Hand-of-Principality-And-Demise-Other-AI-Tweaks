"""Check GHXS v10 against independent Python source and ordinary GHX gameplay."""
import hashlib
import io
import json
import os
from pathlib import Path
import sys
import tempfile

import zstandard as zstd

from ghx_production_codecs import make_chart, run


def packets(src, folder, count):
    import compact_global_ordinal_research as compact
    import strict_storage_research as storage
    seed = folder/"seed.ghxs"
    storage.build(src, seed, count, align_rows=256, packing="columns-literal")
    compress = zstd.ZstdCompressor(write_checksum=True).compress
    with storage.open_view(seed, count) as base:
        for fmt in (4, 5, 7, 8, 9, 10):
            for ranked in (False, True):
                out = io.BytesIO()
                storage._project(base.reader, out, fmt, ranked, tokens=True,
                                 slim=True, dense=fmt >= 9)
                body = out.getvalue()
                flags = (compact.STRIDES.index(base.stride) | (4 * ranked)
                         | (8 * (fmt in storage._LAYERED)) | (16 * (fmt >= 7))
                         | (32 * (fmt >= 9)))
                header = b"GHXS\x0a" + bytes([flags])
                digest = hashlib.sha256(header + hashlib.sha256(body).digest()).digest()
                payload = compress(body) if flags & 8 else body
                yield header + digest + compress(payload)


def main(engine, upstream):
    sys.path.insert(0, str(upstream.resolve()))
    import audit_explicit_ordinal as audit
    import strict_storage_research as storage
    edit, play = engine/"ghx-edit", engine/"ghx-paged-play"
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        scratch = folder/"scratch"
        scratch.mkdir()
        os.environ["TMPDIR"] = str(scratch)
        count = 4097
        notes = [[100 + 4*(i//64), (i//64) % 4, 0] for i in range(count)]
        src, _ = make_chart(folder, "input", notes)
        target = folder/"baseline.ghx"
        run(edit, "--max-notes", count, src, "import-json", target, "--profile", "fast")
        options = ["--max-notes", count, "--page-records", 127, "--stream-events", "--event-digest"]
        baseline = json.loads(run(play, target, *options))
        path = folder/"entrada-ã.GHXS"
        for index, data in enumerate(packets(src, folder, count)):
            path.write_bytes(data)
            # open_view recognizes the suffix independently of gameplay.
            with storage.open_view(path, count) as view:
                proof = audit.check_occurrences(view, src, count, raw_notes=True)
                assert proof["source_match"] and proof["explicit_occurrences"] == count
            stats = json.loads(run(play, path, *options))
            for key in ("verified_notes", "loaded_notes", "judged", "individual_events"):
                assert int(stats[key]) == count, (key, stats)
            assert not stats["skipped_notes"] and not int(stats["misses"])
            assert stats["event_sha256"] == baseline["event_sha256"]
            exported = folder/f"export-{index}.json"
            run(edit, "--max-notes", count, path, "export-json", exported)
            assert json.loads(exported.read_bytes()) == json.loads(src.read_bytes())
            assert path.read_bytes() == data and not list(scratch.iterdir())
        assert index == 11
        run(play, path, "--max-notes", count-1, reject=True)
        for setting in ("GHX_MAX_RECORD_BYTES", "GHX_MAX_ARCHIVE_BYTES"):
            os.environ[setting] = "32"
            try:
                run(play, path, *options, reject=True)
            finally:
                del os.environ[setting]
        path.write_bytes(data[:-1] + bytes([data[-1] ^ 1]))
        run(play, path, *options, reject=True)
        assert not list(scratch.iterdir())
        print(f"GHXS v10: 12 native replays and editor exports, {count} events each, "
              f"4 refusals, scratch clean, SHA-256 {stats['event_sha256']}")


if __name__ == "__main__":
    main(*map(Path, sys.argv[1:]))
