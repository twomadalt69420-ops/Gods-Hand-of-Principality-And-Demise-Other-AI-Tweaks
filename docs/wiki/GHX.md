# Experimental GHX v0.15 import (fork only)

This fork integrates the pinned GHX reader (all block codecs 0–19, both
container revisions, plain and compressed manifests). It does not change
the upstream engine. Enable it explicitly in a desktop build:

```sh
sudo apt-get install cmake ninja-build zlib1g-dev libbz2-dev liblzma-dev libssl-dev rapidjson-dev
cmake -S . -B build/ghx -G Ninja -DGH_ENABLE_GHX=ON
cmake --build build/ghx
```

The existing zstd library is reused. On Windows, equivalent CMake-visible
ZLIB, BZip2, LibLZMA, OpenSSL and RapidJSON packages are required. The flag is
off by default so existing upstream builds (including Android, iOS and
legacy Windows) do not gain mandatory dependencies. These targets have not
yet been qualified for GHX. Put a .ghx beside the song's audio and normal
Psych metadata. The scanner recognises GHX and the common loadChartFile
path reads it directly with no expanded JSON file.

Each validated raw note becomes one StreamedNote, then one gameplay Note.
The GHX-only flag bypasses both loading-time and finalization-time merging;
non-GHX charts retain the existing stacking behavior. The game still sorts
notes chronologically for play, maps raw lanes according to Psych rules
and uses double timestamps/float sustains. This is not arbitrary-precision
gameplay; the original GHX remains exact. Short positive sustains are kept
instead of the regular Psych threshold. Only arrays with three fields and
an optional string, boolean or null type are accepted; other extras, lanes
outside the engine range, and unrepresentable finite gameplay values are
rejected rather than silently dropping notes. A maximum of 10 million
resident records applies. The reader processes individual compressed
blocks, but gameplay is not yet a paged out-of-core runtime. The imported
chart's full note vectors still reside in RAM. The temporal index is not
used for gameplay; all records are checked by hashes, framing and counts.
No external record-list approval is implied.

This is read-only GHX integration. The editor may use its existing output
formats; direct native GHX export, transactional editing, full-scale
gameplay and validation of graphical/mobile/legacy builds remain future work.
The original GHX compressor remains the authoring tool.

The dedicated Experimental GHX integration workflow also builds an opt-in Windows x64 game with static vcpkg dependencies and publishes an experimental artifact only after the integration tests pass. Ordinary inherited Build workflow artifacts do not enable GHX. The dedicated workflow does not publish a release or open a pull request.

## Verified temporal page source (experimental)

`GhxPageSource` in src/ghx_pages.hpp exposes exact raw records and stable
physical (block, row) identifiers. Opening scans the entire archive once,
checks all block hashes and record counts, and verifies embedded temporal
bounds instead of trusting them. It retains a bounded temporal index and
LRU decoded-block cache, not all note records. The default admission limit
is 1 billion records (configurable); index budget 64 MiB, cache 32 MiB.
This limit is not a tested capacity claim. The GHX manifest still has its
64 MiB decoded limit. Archive must remain immutable while open.

```cpp
GhxPageSource source(path);
source.reset("1000", "2000", true); // starts in [1000,2000), or overlapping holds
source.prefetch(4); // explicit synchronous bounded lookahead
for (;;) {
    auto page = source.next(4096, 1u << 20);
    for (const auto& record : page.records) {
        // record.block, record.row, record.section, record.json
    }
    if (page.done) break;
}
```

Queries are exact decimal intervals, with exclusive end, in physical
archive order, not necessarily chronological order. Pagination continues
inside one block even for identical timestamps and notes. Each call accepts
at most 65,536 records and 8 MiB canonical raw record bytes; vector/string
allocation overhead and transient decompressor memory are separate from
this limit. Results own their bytes. Failed page reads leave the cursor
unchanged. Reset starts a fresh query. Prefetch decodes at most four
candidate blocks and does not advance the cursor. The reader is confined
to one calling thread. This is the source layer for future out-of-core
judgement, not a replacement for the existing resident Session. Gameplay
still has the existing 10-million-note limit and current uint32 script IDs.
The paging tests cover exact duplicates, unsorted blocks, overlap, corrupted
indices, cache eviction and record/byte budgets.

The `ghx-pages` executable is a diagnostic: for example `ghx-pages chart.ghx 0 60000 --overlaps --page-records 4096 --max-notes 1000000000` prints a JSON report of the verified global count, matched records, page counts, cache charges and elapsed times. It does not expand the chart to disk or judge gameplay. Byte continuation avoids rescanning earlier records in the same decoded block. CI includes a 100,000-record synthetic dense query with a 511-record page limit. Cache charge is not a process-wide RSS measurement.
