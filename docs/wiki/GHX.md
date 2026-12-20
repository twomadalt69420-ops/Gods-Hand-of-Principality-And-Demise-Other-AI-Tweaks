# GHX in Pulseforge Rewrite 2.8.0 (GHX)

Ordinary builds include resident playback using the bundled libraries.
The scanner accepts ordinary charts with a supported base revision below
6 and at most 10 million records. Place a `.ghx` next to the song's audio
and normal Psych metadata. The loader reads it directly. Portable builds
can create ordinary GHX files from the Song tab. Reopening an existing
GHX for editing requires the full desktop editor. Disable portable GHX
with `-DGH_GHX_PORTABLE_READER=OFF` if required.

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

## Creating a GHX in the chart editor

Open a song in Freeplay and press **7**. For a song without a chart,
place the audio in the songs folder first. The editor opens a blank grid
at 120 BPM. Set the tempo and place individual notes on the grid. In **Song → Save as** select **GHX .ghx**, then choose **Save (F2)**
or **Save and play**. The song list rescans the new file before a playtest.
A built-in song gets a copy in the songs folder. A custom chart keeps its
JSON. Higher-priority legacy binaries move to numbered backups. A separate
events file participates in the same save. Leave **Events in events.json**
enabled when an external events file was loaded. The editor checks the
loaded contents before replacing that file and checks for external events
in the chart and audio folders. Loose audio and built-in tracks are staged
before the GHX is published.

Each replaced file keeps its own numbered backup. If a save is interrupted,
close all editors and make a copy of the affected song folders. Inspect
`.gh-save-lock/recovery.txt` in each folder, compare the destination,
backup and staged files, and restore one consistent set before removing
the lock directory. A missing map can indicate an interruption before the
first rename or during cleanup. Never execute instructions from a mod.
Recovery is manual. A filesystem error during a live save triggers rollback.

Each note is sent directly to the writer in editor order. Its section,
length and complete JSON token contribute to an ordered SHA-256 digest.
The editor reopens the staged chart and checks that digest, the note
count and the metadata before committing. Further saves in the same
session check the previous file hash. An unrelated GHX or GHXS with
the same stem blocks a new save. The ordinary editor refuses empty
charts, grouped counts, AutoChart data, multipliers and events unsupported
by paged gameplay. For exact import of existing JSON containing coincident
notes, use the full converter before the ordinary editor groups them.

Portable builds write revision 1 with stored or DEFLATE blocks. Full
builds write indexed files and switch to paged directories above
32,768 notes. The full JSON converter selects a compressed flat index
for input files up to 256 KiB. Larger files keep paged directories.
Full builds use the max profile on small charts and balanced on larger
ones. Set `GHX_COMPRESSION` to `fast`, `balanced`, `max` or `absolute` before
launching the game to override the compression search for new charts
and conversions. The absolute search can make saving substantially slower.
For predictive columns up to 256 KiB, max and absolute compare two extra
raw LZMA2 settings. Each candidate uses the existing codec 21 framing.
Both resident and paged playback read compact integer triples directly.
Decimal times, exponents and note types use the game's JSON parser.
All saves do a full verification pass. For automated
testing use `godshand --editor SONG Normal --editor-save-ghx` on a
chart without a same-stem GHX.

## Dense GHX lanes

Adaptive detail can draw identical coincident heads and matching hold
trails once per lane. Their IDs, input judgements and hold completions
remain separate. Full detail keeps individual sustain draws. Per-note
visual overrides disable the GHX sharing path. The Skipped display tracks
hits whose heads were never represented on screen. It does not report
records lost in decoding or missed judgements. Near neighbours at
different times can still be culled by the pixel gap.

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

For stronger compression after saving, the standalone GHX tools can take
the editor's ordinary file directly. Run
`python strict_storage_research.py build song.ghx game.ghxs --engine-v10`
with a fresh output name. Keep the editable GHX and use the read-only GHXS
for playback in a full desktop build.

From the [standalone GHX project](https://github.com/deatuamae67-crypto/GHX---Gods-Hand-Extreme-Chart)
with Python and its codec requirements installed, choose a fresh output name.
Use the desktop target because the unconstrained optimizer can choose an
earlier GHXS transport.

```sh
python strict_storage_research.py build song.json song.ghxs --engine-v10
python audit_explicit_ordinal.py song.ghxs --source-chart song.json --source-note-bytes
ghx-paged-play song.ghxs --stream-events --event-digest
```

The last command uses the full desktop tools. For Freeplay, put
`song.ghxs` beside the audio in `songs/song/`. Use a separate test folder
if a same-stem ordinary GHX or legacy chart would take precedence.

A full build opens a strict transport as read-only input. It stages the
verified projection, restores the records into a temporary GHX file and
uses the ordinary paged reader. Budget space for the projection and
cache while validating and two cache copies during delivery. Set
`GHX_MAX_ARCHIVE_BYTES` and `GHX_MAX_RECORD_BYTES` to tune the independent
archive and record limits, each 8 GiB by default. Brotli input requires
the Brotli decoder at build time. Keep the original GHXS as evidence.
Validation reads all notes once before gameplay begins.

### Built-in song comparison

The cross-reader workflow runs `tests/ghx_builtin_charts.py` on all
built-in difficulties, counting every input note. Both desktop formats
must produce the original JSON values, identical scores and event
digests, without skips or misses. The temporary legacy files provide
size references only. The test publishes no game charts.

Local run on 14 difficulties and 5,018 notes, including headers and metadata

| Format | Total bytes |
|---|---:|
| Psych JSON | 271,983 |
| THR | 28,400 |
| Ordinary GHX, default engine conversion | 20,302 |
| Ordinary GHX, absolute engine conversion | 16,635 |
| GHC | 14,504 |
| GHB | 13,368 |
| GHN | 11,583 |
| GHXS v10 from the desktop profile | 8,231 |

The previous paged engine export used 22,786 bytes for the same inputs.
The default and absolute runs both reproduced the JSON values and game
event digests, including after direct conversion from GHX to GHXS.
These are measurements for this corpus. Chart structure and compressor
versions affect sizes. The test checks playback and prints the current
sizes without making a size threshold a condition of correctness.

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
