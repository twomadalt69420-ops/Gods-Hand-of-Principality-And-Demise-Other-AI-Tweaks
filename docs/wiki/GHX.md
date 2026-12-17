# GHX in Pulseforge Rewrite 2.8.0 (GHX)

Ordinary builds include resident playback using the bundled libraries.
The scanner accepts ordinary charts with a supported base revision below
6 and at most 10 million records. Place a `.ghx` next to the song's audio
and normal Psych metadata. The loader reads it directly. The portable
configuration has no GHX writer or paged editor. Disable the portable
reader with `-DGH_GHX_PORTABLE_READER=OFF` if required.

For paging, editing and verified export to a fresh file, select the full
desktop build. It takes precedence over the portable option.

```sh
sudo apt-get install cmake ninja-build zlib1g-dev libbz2-dev liblzma-dev libssl-dev libbrotli-dev rapidjson-dev
cmake -S . -B build/ghx -G Ninja -DGH_ENABLE_GHX=ON
cmake --build build/ghx
```

The existing zstd library is reused. On Windows, equivalent CMake-visible
ZLIB, BZip2, LibLZMA, OpenSSL and RapidJSON packages are required. The full
build exports individual records. It rejects implicit multipliers and
keeps the original source intact.

## Converting physical notes

In a full build, use `godshand --convert song.thr song.ghx` or
`godshand --convert Chart.bin song.ghx` with a fresh destination.
The converter hashes the original file, stages each note in source order,
checks the source hash again and verifies the ordinary GHX against the
staging file before publication. Keep the original for provenance.

- FNC1 v2 and v3 columns are read in windows of 8,192 cells. V4 checks
  the three streams and their CRCs. Every cell must represent one note.
- THR reads one note file at a time, including filtered records and
  standard exact lengths. Select a bundled chart with `song.thr#2`.
  For legacy timed sections the next section start determines the beat length.
  Invalid timing, Haxe extras and inconsistent counts fail the export.
  Keep enough space for the staging JSON and final chart.
- No implicit title, offset, count or format substitution is performed.

## GHXS v10

A full build opens a strict transport as read-only input. It stages the
verified projection, restores the records into a temporary GHX file and
uses the ordinary paged reader. Budget space for the projection and
cache while validating and two cache copies during delivery. Set
`GHX_MAX_ARCHIVE_BYTES` and `GHX_MAX_RECORD_BYTES` to tune the independent
archive and record limits, each 8 GiB by default. Brotli input requires
the Brotli decoder at build time. Keep the original GHXS as evidence.
Validation reads all notes once before gameplay begins.

## Resident playback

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
resident records applies. Resident playback
holds note vectors in memory. All records are checked by hashes, framing
and counts. External record-list approval remains a separate step.

## Verified temporal page source (full build)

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
to one calling thread. The full build has a separate paged playback path. The resident limit above applies to the in-memory loader.
The paging tests cover exact duplicates, unsorted blocks, overlap, corrupted
indices, cache eviction and record/byte budgets.

The `ghx-pages` executable is a diagnostic: for example `ghx-pages chart.ghx 0 60000 --overlaps --page-records 4096 --max-notes 1000000000` prints a JSON report of the verified global count, matched records, page counts, cache charges and elapsed times. It does not expand the chart to disk or judge gameplay. Byte continuation avoids rescanning earlier records in the same decoded block. CI includes a 100,000-record synthetic dense query with a 511-record page limit. Cache charge is not a process-wide RSS measurement.
