# Native transactional GHX editor (experimental)

Build with GH_ENABLE_GHX=ON. The ghx-edit tool lists exact original records
in a temporal interval, including crossing sustains. Each line contains
block, row, section and JSON, separated by tabs. Addresses refer to the
immutable input, not a renumbered edited view.

    ghx-edit chart.ghx list 1000 2000
    ghx-edit chart.ghx apply edits.txt new-chart.ghx

Operations file (one operation per line, zero-based addresses):

    replace 0 1 [100,0,0,"Alt Animation"]
    delete 0 2
    append 1 [250,3,100]
    revert 0 2
    replace new 0 [275,3,100]
    delete new 0

Replace changes an exact note array, delete removes one record, append
adds one explicit record at the end of an existing section (including
an empty section), revert cancels a replacement/deletion. No automatic
sorting or grouping: edits may make a chart unsuitable for the current
globally ordered paged gameplay, even though GHX remains valid. The core API supports clearing all pending operations. CLI list remains
an original query; the integrated editor also supports an effective view.

The default admission budget is one billion original notes; pending edits
are capped at 100,000 operations and an approximate 64 MiB charge.
The original file is hashed before/after admission and save. Save streams
the original records into the native compressor (balanced by default),
rebuilds the revision 2 temporal index, checks the exact record digest,
count and original chart metadata bytes, and verifies all indexed bounds.
A temporary directory on the destination filesystem is used; publication
is by hard link without overwrite. Filesystems without hard links fail
safely. Source must remain immutable; this is not protection against
adversarial concurrent modifications. Power-loss durability is not
guaranteed. Full recompression remains available; incremental mode preserves verified unchanged blocks. Neither mode materializes the entire chart in RAM.
No claim of a fixed whole-process RAM limit: decoder, compressor workers,
index and metadata have separate budgets.

This is an experimental editor engine and CLI, not yet the normal chart
editor. All 20 native codec encoders are available through WriterOptions;
the GUI and direct JSON import/export remain separate work.

## Integrated desktop editor screen

Selecting a GHX chart in the usual chart editor menu opens a dedicated
paged record screen instead of the resident editor. It loads and validates
asynchronously, shows up to 12 records per page, permits 1-second
window navigation and exact time lookup, and accepts exact JSON replacement,
deletion, revert and append. F2 saves a new sibling archive asynchronously;
the source is never overwritten. Original and effective views use stable
record identities. F8 discards the journal; Esc warns before discarding it.
This initial tabular UI is not a full piano-roll editor, and does not play audio,
edit events or support drag-and-drop.
The ordinary editor remains unchanged for other formats. Interactive UI
validation remains outstanding.

Visible original rows show a replacement/deletion overlay without an extra block decode. The effective view includes newly appended or moved-in records. The editor's command-line export testing path accepts a fresh `.ghx` output and saves a verified copy; `--editor-export` to JSON is not supported in this mode.

Choose the compression profile via F10 in the GUI (balanced/absolute), or use `ghx-edit chart.ghx apply edits.txt new-chart.ghx --profile absolute --workers 4 --block-size 1048576`. Absolute searches the native candidate family and may take substantially longer; no global compression optimality is implied.

Undo/redo: Ctrl+Z and Ctrl+Y reverse individual replacement, deletion, revert
and append operations. Duplicate original addresses remain independent, and
identical appends remain separate records. The history is capped at 512 steps
and an approximate additional 16 MiB by default; oldest history is evicted
without changing active edits. A successful divergent edit discards redo.
Clearing the journal (F8 twice) also clears history. Saving a copy does not
clear history. The byte charge is not a process-wide memory bound.

Page Up / Page Down navigate through the current original query; F3 is also
next page. The editor remembers up to 512 preceding page cursors, not copies
of note arrays. Changing the time window clears this navigation history.
Backspace removes a UTF-8 character while editing; Escape cancels text entry.
Exit and clear confirmations persist until confirmed or explicitly cancelled
(Enter cancels exit; Escape cancels clear).

Incremental save: the balanced GUI mode reuses original verified compressed
blocks when no original row is edited and no insertion belongs inside the
block's section span. Absolute GUI mode recompresses every record. CLI full
recompression is unchanged by default; add `--reuse-blocks` to opt in.
Reused blocks keep their original codec and size, regardless of the requested
profile or block size. The index, offsets, metadata and footer are rebuilt.
Every source block is still decoded and validated, and every output record
is independently checked against the intended sequence and digest. This
reduces compression work, not the full-file I/O and verification cost.
The save report includes `reused_blocks` and `reused_records`.
The fork's vendored GHX reader/writer has a local verified-block extension;
this does not change the on-disk GHX specification.

F11 toggles the original-record view (with deletion overlays) and the effective
window, which is the default. The latter filters changed originals and adds
matching replacements and insertions using exact decimal time and sustain
endpoint comparisons. Unchanged originals are paged first, then matching
journal rows; this is not a chronological sort. The original index stays
immutable; only the bounded journal is scanned on each reset. Changes and
undo/redo reset effective pagination to the first page. Appended rows are
individually editable with F4/F5, even before saving. F6 revert applies only
to originals; use undo to reverse inserted-record edits.
Inserted records have monotonic session-local IDs, starting at zero, which
are not recycled after delete, undo, divergent edits or clear. Redo restores
the same ID. CLI operations refer to inserted notes as `new ID`, as above;
IDs are assigned in order of successful appends within an apply invocation.
Saving orders inserted notes by section and creation ID, preserves identical
notes independently, and does not serialize editor IDs into the GHX format.

Tab toggles a page-local horizontal timeline in the effective view. Raw
lane numbers are grouped and each physical record has its own selectable
row, even for coincident duplicates. Sustains are clipped to the window.
Click a row to select its exact identity; F4/F5 edit/delete it through the
same transactional journal. Display coordinates use doubles only for drawing;
no JSON is reserialized. Records outside display numeric limits remain
accessible in the exact table. The timeline intentionally shows one page
(up to 12 records), not a whole dense window, and is a first step toward a
full piano roll. Zoom, direct drag, multi-selection and audio remain separate.

Ctrl+click toggles page-local selection and Ctrl+A selects the current page.
F5 deletes selected identities, M shifts them by a signed integer millisecond
amount. Multiple edits are one atomic undo/redo transaction; a budget or
validation failure leaves the prior journal and redo history intact. The
batch staging copies only the bounded edit journal, not the original chart.
Timestamp shifts use exact decimal arithmetic (bounded 4096-digit span) and
replace only the first numeric token; all other JSON bytes are unchanged.
The section and raw lane remain unchanged. No sorting is performed; a shift
can make an otherwise valid GHX archive incompatible with ordered gameplay.

Drag a note head horizontally in the timeline to shift its timestamp. If
the head is already selected, drag moves the whole current selection. The
preview is visual only; release commits one exact integer-millisecond batch,
Escape or focus loss cancels it. The drag is limited to one viewport width
(1000 ms per gesture); use M for larger signed shifts. Ctrl+click can deselect
all records. Single-record JSON edit/revert requires exactly one selection.

The core `transformMany` applies time, raw lane and sustain deltas together
as one atomic undo step. Only modified numeric tokens are rewritten. Lane
arithmetic is checked signed 64-bit integer arithmetic; a negative resulting
lane or duration, overflow or exact decimal span failure rejects the entire
transaction. No automatic lane wrapping or section relocation is performed.

Timeline zoom: mouse wheel or Q/E halves/doubles the window width (125 to
64000 ms), anchored at its left edge. Arrow keys move one current window.
Dragging a head also applies a relative raw-lane delta (one lane per 30
canvas pixels vertically, bounded to +/-12 per gesture); the row remains a
physical-record row, not a fixed lane track. Drag a visible, sufficiently
long sustain tail to resize it. The entire selection is transformed in one
transaction. M/L/S enter signed integer time/lane/duration deltas directly,
including creating sustains from taps. Negative final lane/duration rejects
all changes; gameplay lane count and section semantics are not inferred.

P toggles the fixed-track piano roll, separate from the 12-record table
and Tab timeline. It shows 8 raw lanes at once; [ and ] move the lane viewport.
The page cap is 2048 explicit records, with the existing 8 MiB raw page
budget. PgUp/PgDn traverse dense windows without materializing the full
chart. Coincident heads may visually overlap but each remains an individual
mark; repeated clicks cycle the identities, Ctrl+click adds/removes an
identity, and right-button rectangular selection selects every head inside
(including duplicates). Selection is page-local; the exact table remains
available for out-of-range or visually indistinguishable records. Dragging
uses the same exact transactional transforms. This is raw-lane editing,
not a mapping to the chart's player/opponent or mania key configuration.

Audio preview uses Library::reloadAudio (instrumental and available voices,
without loading resident chart notes) and the existing Mixer clock plus the
chart offset. Space starts/stops playback; click the time ruler to seek.
The viewport follows the playhead with bounded queries. Editing is disabled
while playing; Space or Escape stops playback first. This is audio preview,
not full gameplay simulation or sample-accurate validation on real hardware.

Metadata edits use exact JSON member spans, not a floating-point DOM rewrite.
`set-song KEY JSON` changes or inserts a song field other than `notes`,
which is reserved to protect the section skeleton. `ghx-edit SOURCE events`
lists zero-based current Psych event-group indices. Operations: `event-append
[100,[["Change Scroll Speed","1","0"]]]`, `event-replace 0 JSON`, and
`event-delete 0`. Event indices refer to the current array after preceding
operations, not persistent note IDs. Events retain order and duplicates;
external events.json is not modified. Metadata snapshots are capped at 8 MiB,
charged to the edit and undo budgets, and committed with the same verified
save. No notes are reserialized; incremental save can reuse all note blocks.

G opens the embedded event-group panel (12 displayed per page). F4 replaces
an exact group, F5 deletes it, F7 appends; arrow keys and PgUp/PgDn navigate.
B opens a song-field name/value dialog, using exact JSON (e.g. bpm then 180).
The GUI limits each text entry to roughly 1 MiB; use the core/CLI for larger
values within the metadata budget. Undo/redo is shared with note edits; the
preview offset is refreshed after metadata changes. Escape/G returns from the
event panel to the note view. External event files are not changed.

Streaming conversion: `ghx-edit SOURCE.json import-json NEW.ghx` creates an
indexed GHX with verified ordered note digest. `ghx-edit SOURCE.ghx
export-json NEW.json` reconstructs the Psych chart in section order.
`apply` with a .json destination exports the edited chart directly, without
an intermediate compressed archive. Every note array is copied individually
with exact numeric tokens and internal whitespace; metadata token spelling
and order survive, although insignificant metadata whitespace may change
on import. Output is verified with a second streaming scan and published
only via a no-overwrite hard link. The existing note, index, block and
manifest budgets still apply; supported input is Psych song.notes format.

F12 exports the current effective chart directly as a fresh sibling JSON
file from either note or event view. The existing background save worker
performs verification before publication. Automated --editor-export now
accepts either .ghx or .json. Whitespace outside the note's opening and
closing brackets is treated as an array separator, not part of its identity.

Scale benchmarking (Linux, GNU time):

    python3 tests/ghx_scale_benchmark.py --bin build/ghx --out build/scale --notes 100000 1000000

The harness measures native process wall time/peak RSS, archive size, full
verification/index time, bounded query time, direct edited JSON export and
incremental save. It independently generates canonical expected JSON and
compares whole-file SHA-256 digests, including duplicates. Results are not
claims until the corresponding stages complete successfully. Manual Actions
workflow offers 100k, 1M, 10M and 100M record sizes; larger local runs require
adequate disk/time. These are synthetic data, not a claim about all charts.

CLI admission budgets can be raised explicitly before SOURCE:
`ghx-edit --max-notes N --index-mib N --cache-mib N SOURCE ...`.
Import accepts `--profile`, `--workers`, and `--block-size` after destination.
The default 1-billion-note admission limit remains for ordinary commands;
raising it does not remove flat-manifest, parser, index or active gameplay
limits. Import's internal index verification now honors the explicit index
and cache budgets. ghx-pages accepts the same budgets after its interval.
The benchmark accepts --index-mib and --cache-mib and records both in its
report. Changes to the benchmark workflow/script trigger a 1M-record run;
the manual workflow still offers the larger scales.

Revision 3 compatibility (ported from the standalone GHX paged directory):
`--page-rows 256` on import-json or apply writes a paged archive, retaining
verified compressed-block reuse. Zero selects the legacy flat layout.
Readers support indexed/unindexed rev3 directories and resumable exact
physical record pages. Page summaries are bounded by the index budget;
if they do not fit, queries scan directory pages instead of rejecting solely
for a full per-block index. Admission still verifies every record. The
remaining chart skeleton is resident (configurable GHX_MAX_MANIFEST_BYTES
for reader/writer/import), not a paged section store. New upstream codec
extensions are not included in this port.

The graphical editor preserves the source's revision-3 directory width on
save (flat source files still produce flat indexed outputs). The benchmark
accepts `--page-rows 32` for a paged archive and verifies the header revision.
The scale workflow now runs 10M explicit records by default with 32 block
entries per directory page. Existing flat benchmarks use --page-rows 0.

Full admission can now feed an ordered-record visitor while checking the
archive and temporal directory. Import and incremental save compute the
candidate digest in that same pass rather than decoding all records twice.
The visitor is provisional until successful construction, and cannot be
used with the opt-in trusted-index mode. No verification is omitted.

Revision 4 and 5 archives can now be read, queried, edited and exported.
The reader validates compact headers, model bank shape/frequency sums,
and every raw block digest. When saving to revision 1–3, non-trained
payloads can be reused with a reconstructed legacy header. Codec 27
payloads are re-encoded because their shared model bank is not portable
into a legacy archive. This is read compatibility only: writer output
remains revision 1–3. The independent Python fixtures include rev4,
rev5, invalid banks and codec 27 with raw column substreams; trained
entropy substreams still need dedicated interop tests.

Native revision 4 output is available via `--page-rows 32 --compact-blocks`
on import-json or apply. Compact headers retain the same record SHA-256
and compressed payload; the writer rebuilds the paged directory. The GUI
preserves compact framing from revision 4/5 sources, but saves revision 5
as revision 4 (trained blocks are recompressed). A compact flag without
paged output is rejected. Regression checks exact ordered records across
rev3/rev4/trained rev5 -> rev4 saves. Reused block counts refer to payloads,
not necessarily identical framing bytes.

Independent rANS fixtures now exercise actual trained entropy substreams,
not just the raw substream branch of codec 27. The fixture contains 384
individual records in three blocks, each with five separately encoded
columns and a valid nonuniform model bank. A different but structurally
valid bank must fail entropy decoding or block integrity verification.
The editor must decode and rewrite all trained blocks to revision 4.
This is a focused wire-format test, not an archive-training implementation.

Native trained JSON import: `ghx-edit SOURCE.json import-json DEST.ghx
--train-models` first produces a verified revision 4 baseline (default
32 page rows), collects five fixed-size histograms over bounded decoded
blocks, normalizes positive frequencies to 4096 and tests trained rANS
columns against standalone compressed payloads. Revision 5 is selected
only when the complete verified archive is smaller, including model-bank
and directory overhead. `--force-models` is an explicit revision 5
conformance option, not a size guarantee. Both candidates are independently
checked against the original ordered source digest and skeleton; temporary
files are removed on exit. This is native JSON import training, not yet
training directly from edited archive overlays or an existing GHX source.

Direct edited GHX training uses the same bounded candidate writer as JSON
import: `ghx-edit SOURCE.ghx apply OPS.txt DEST.ghx --train-models` (or
`--force-models` for conformance). The baseline is built from the edit
journal, independently checked against the exact intended record stream,
then trained and checked against the same digest and skeleton. The smaller
complete candidate is atomically published unless forced; source integrity
is checked before publication. GUI F10 cycles balanced, absolute, and
absolute + trained selection. Reuse counters describe the baseline pass,
not the number of unchanged payloads in the final trained archive. The
CLI reports the published revision. JSON export rejects training options.

Native JSON import supports `--section-rows N` (1..4096), compact indexed
revision 6, with a small root containing empty song.notes. Each section
skeleton is emitted to a disk-backed page spool independently of note
blocks. Original exact note arrays and compact metadata tokens are
verified separately by ordered SHA-256 digests before publication.
`--train-models` compares whole verified revision 6/7 files; `--force-models`
forces revision 7 for conformance. Section pages are reparsed one at a time
for training, retaining their exact compact tokens. The editor still
refuses rev6/7 sources; this change adds native import/write support only.

The editor opens revision 6/7 without constructing a flat section array.
Section validity for insertions is checked lazily by the authenticated
reader, and source section pages are available through the editor API.
GHX save preserves the source page width and separately verifies ordered
section metadata tokens and the edited physical note stream. Default
save emits revision 6; trained selection compares 6/7 and forced training
emits 7. Root song fields and events remain editable. Section page content
is preserved (apart from insignificant whitespace on trained output).
Direct JSON export of section-paged charts is explicitly refused until a
streaming section-aware exporter is implemented; no partial JSON output
is published. Legacy edited sources cannot request section paging yet.

Revision 6/7 JSON export streams authenticated section pages alongside the
physical note traversal and bounded edit journal. Empty and missing note
arrays remain distinct. The independent scanner's optional section visitor
returns a root with empty song.notes, allowing both ordered metadata and
note digests to be compared without rebuilding the section array. Legacy
export keeps its existing behavior. The output is verified before atomic
no-overwrite publication; surrounding note separator whitespace is normalized.
Tests cover edited trained and untrained sources, exact metadata tokens,
missing/empty note arrays, reimport and rejection of existing destinations.

Direct conversion from legacy GHX to section-paged GHX is available through
`ghx-edit SOURCE apply OPERATIONS.txt DESTINATION --section-rows N` (an empty
operations file performs conversion only). Existing revision 6/7 sources
can also change the section page width. Source section order, root metadata,
physical records and independent candidate verification are preserved.
Legacy input metadata is still resident as required by its original layout.

### Reframe grouped directories without recompressing notes

`ghx-edit SOURCE reframe-groups DESTINATION` compares complete verified candidates with widths 0 (flat), 16, 64 and 256, retaining the original bytes if no candidate is smaller. `--directory-groups N` explicitly forces that layout. The command accepts compact base revisions 4–7, including revision 8 wrappers. It preserves the exact compressed note and temporal-page prefix, exact section-page payloads, the chart JSON and model bank. Every candidate is independently admitted and compared by ordered record digest, page entries and prefix hash, then the winner is published with a same-filesystem no-overwrite hard link. JSON output reports the candidate file sizes and selected width (-1 means unchanged). This is a finite directory-layout search, not a global codec optimization; each candidate still incurs a full validation scan.

### Whole-archive parameter search

`ghx-edit SOURCE.json optimize-json DEST.ghx --block-sizes 65536,262144,1048576 --page-targets 0,32,256 --section-targets 0,256 --group-targets 0,16,64,256 --profiles absolute --compare-adaptive --compare-headers --compare-manifests --train-models` enumerates compatible candidates. Lists are comma separated. Zero means flat/unpaged/ungrouped as appropriate. By default the command uses one compact indexed layout (1 MiB blocks, 32 page rows, no section/group paging, Absolute); explicit lists widen the search. Legacy headers and flat manifests are compared only where applicable; trained and grouped layouts require compact paged blocks. Each candidate is verified, and grouped alternatives are reframed from the verified ungrouped candidate instead of recompressing. Source fingerprints are checked throughout. The result reports the exact tested candidate count, file size and winning parameters; ties use a deterministic parameter key. The search fails transactionally if any eligible candidate cannot be generated or verified (e.g. resource budget), rather than quietly excluding it. It is exhaustive only over the supplied finite grid. Training currently performs a second validated pack; it is deliberately not a one-pass heuristic. Temporary storage can reach the size of the winner, baseline and one grouped candidate; full scans and repeated compression are expensive at extreme scale.

The layout search now retains one private verified untrained compression baseline for each (block size, compression profile, adaptive flag). Other page/section/header/manifest configurations reuse its exact standalone compressed blocks, not reconstructed or counted notes. Source parsing, ordered record/section digest checks and full candidate verification still run independently. Training still encodes trained alternatives per layout. JSON output reports `compression_passes` (full standalone codec passes) and `reused_layouts` (layout packs using the verified baseline; grouped reframes excluded). `--no-reuse` disables the optimization for independent reference comparisons. One extra compressed baseline is retained on disk, never all notes in RAM.

The optimizer now also retains one verified trained baseline per compression key. Both codec 27 and standalone blocks in that baseline are reused exactly only with the same immutable model bank; the ordinary standalone-reuse contract is unchanged. `training_passes` reports full bank-training/codec-27 candidate passes and `reused_trained_layouts` reports the layout packs that avoid these passes. The source and every candidate are still independently validated. At most one extra trained baseline is kept on disk alongside the untrained baseline. `--no-reuse` continues to provide an independent reference path.

The optimizer now captures an ordered source record digest and a section-metadata spool once, with exact compact root metadata (flat or paged). Layout-only candidates replay the authenticated section spool and verified compressed blocks instead of re-parsing the JSON notes. New compression keys still parse the source and compare their record/section digests and skeleton to the snapshot. Full source fingerprints bracket snapshot creation and final publication; no intermediate raw-file hash scans are needed in cached mode. No uncompressed note spool is created. `--no-source-cache` retains per-candidate source parsing and fingerprint checks for reference. Output reports `source_parse_passes` and `source_hash_passes`, which count only the original JSON scans (not candidate archive validation or hashes). A flat root is materialized only when an unpaged section target is requested and remains subject to the configured manifest budget.

### Optimizer performance benchmark

Linux: `python3 tests/ghx_optimizer_benchmark.py --bin build/ghx/ghx-edit --out build/optimizer-benchmark --notes 100000 1000000 --repeats 3`. Compare no reuse, block/model reuse without source caching, and all reuse. Each mode searches the identical 32-layout grid, checks the exact winner SHA-256, exports all explicit notes and compares the source bytes. Dense and irregular fixtures are generated independently. The report includes wall time, GNU time peak RSS, sampled unique-inode logical and allocated disk usage (including private temporary outputs in the run directory), actual optimizer counters and medians. Disk peaks are lower-bound samples, not exact maxima; unnamed temp files outside the run directory and system page cache are not included. One-repeat CI smoke is not a statistically robust performance claim. The workflow supports larger manual runs and retains partial reports on failure.

### Exact consecutive encoding windows

The native writer now reuses a completed or pending compression result only when the consecutive raw input windows have byte-identical record framing and identical row counts. Writer options and the private model bank are fixed. Every physical block is published again in full with independent offsets and normal hashes. Shared futures preserve ordered publication without launching duplicate worker tasks. The cache keeps one previous window and its results in addition to the bounded worker queue. This is a throughput optimization, not a smaller wire representation. `--no-block-cache` disables the encoder cache in import, optimization, apply and scale generation, independently of layout reuse. The scale generator reports window hits and misses; those counters do not count notes or necessarily equal output blocks with adaptive segmentation. Native tests compare complete archives across cache states and worker counts, including section changes, distinct note bytes, trained banks, and indexed/unindexed layouts.

Decoded-window cache (upstream 76a1ed995f3b8c8bfe4bc60fcdd54bb56448aa17): one previous compressed payload and decoded block, keyed by codec, raw size and exact bytes, fixed archive model bank. Every physical frame is read and hashed independently and all record/count/section/bounds checks still execute. A shared immutable raw buffer protects reentrant callback lifetimes; owned block snapshots remain independent. Reader's optional second constructor argument and StreamingOptions::reuse_decoded_blocks disable the cache. Counters report decoder work, separate from the temporal LRU. The memory overhead is up to one compressed and one decoded block (plus normal in-flight/snapshot buffers); no whole-process memory bound is implied.

The initial decoded-cache port at 9c53706 failed compilation because reader.cpp did not define the string alias S. Use explicit std::string in the owning buffer and snapshot copies; trigger grouped scale again on reader changes. The failed compilation provided no runtime evidence for the decoded cache or billion-record scale.

### Bounded parallel admission

Opt-in `ghx-paged-play chart.ghx --admission-only --validation-workers 4 --validation-buffer-mib 64` for paged GHX, with the original sequential path default. Ported from standalone dd5b0674e542f804114b523a7749891ce825f090 with fork-specific addressed callbacks and section metadata handling. One Reader reads and authenticates physical frames and directories; up to four workers verify checksum, local note shape and exact temporal bounds, using the existing immutable bank. Caller consumes results in physical order, checks section membership and global count/order and emits original block/row/offset identities. No worker calls gameplay callbacks or seeks the archive stream. Budget charges queued compressed and decoded bytes, with worst-case room reserved before reading another block; codec scratch, metadata, thread stacks, cache and allocator overhead are additional. Parallel mode does not reuse the sequential decoded-window cache. Flat TemporalReader admission remains sequential; low-level Reader parallel traversal supports flat layouts. No wire change. No throughput improvement is asserted before benchmark evidence.

### Admission benchmark

`ghx-paged-play --admission-only --verify-admission-digest` emits SHA-256 of the concatenation of all ordered admission page fingerprints, including physical block/row/section and exact note bytes through the existing fingerprint function. Compare only the same archive and page settings; this is not the ordinary raw-record digest. The new benchmark verifies full digest equality, sampled section timing, ordinal seeks, disk-backed indexing and total note count across worker counts and buffer budgets. GNU time peak RSS includes the native process; wall time includes final digest/seek checks, while index_seconds measures construction. Three repetitions rotate execution order. No speedup is assumed. Synthetic tests include genuinely identical consecutive blocks, changing dense timestamps and irregular notes. The prior 100-million-note scale fixture had zero encoder-window cache hits, so differing runner times cannot establish a cache speedup.

### Resumable fixed-window import

`ghx-edit --max-notes 1000000000 chart.json import-json chart.ghx --profile absolute --block-size 8388608 --page-rows 32 --section-rows 128 --directory-groups 64 --checkpoint chart.native-journal`

Repeat the same command after interruption. Checkpoint mode uses one worker by default and rejects an explicit larger worker count or model training. The GXNJ v1 journal (upstream 915b858c9a1b743da28f3dd81638e06eaddd1491) binds the source SHA-256 and nine writer settings; it verifies each recovered compressed/raw SHA-256, decodes and compares against exact source bytes, syncs every new frame, and repairs only a truncated terminal frame. A complete invalid frame is rejected. The journal is separate from the archive and retained after success. The source must still be replayed and the final candidate independently verified using the fork's record and section digests before atomic no-overwrite publication. A stale .lock directory after a hard kill may be removed only after confirming that the process is no longer running. Keep the journal in a private trusted directory; hashes are not signatures. Use the same binary/settings for byte-identical uninterrupted compression comparisons. No adaptive segmentation, trained models, parallel checkpoint encoding, or global-search checkpoint yet. The pause threshold counts new durable frames, and paused output is not valid GHX. No wire change or note aliases. File sync is not a universal filesystem crash-durability guarantee.

### Whole-window adaptive and parallel checkpoints

Ported from upstream c1d07a96662fcbf833639fc08996ccaeeb459387. GXNJ v1 fixed single-worker checkpoints remain unchanged; `--adaptive-blocks` or explicit `--workers 2..4` selects v2. V2 stores each complete selected partition as exact physical frames; compact frames are reconstructed into the fork's internal legacy Result representation before normal publication. Every frame is independently decoded against its source slice and checked at record boundaries; exact temporal bounds are rebuilt. Only the writer thread reads or commits the journal. Workers encode owned raw windows; commits are ordered and synced before publishing each window. V2 counters and pause thresholds count source windows, not the number of selected frames. Adaptive v2 supports changing workers 1..4; fixed v2 supports 2..4, while 1 selects v1. A partially written terminal window is discarded as a unit; complete corrupt frames fail closed. Uncommitted parallel work can be lost. Up to four windows, their task copies/results and codec scratch can coexist; this is not a process RAM bound. Training and global optimization recovery remain unsupported. No GHX wire change.

### Checkpointed model training output

`--train-models` and `--force-models` can now accompany `--checkpoint PATH`. The conventional baseline is recovered using GXNJ v1/v2. A separate `PATH.trained` GXNJ v3 journal binds the baseline file SHA-256, original journal header and exact normalized model bank, then records each verified trained-stage physical block. It is not a new GHX wire revision. Each recovered frame is independently decoded using the same immutable bank when codec 27 is selected and checked against the exact baseline raw record bytes. It cannot change the baseline partition. The original source, section and record digests are still checked before publication; normal training selects the smaller candidate, forced training retains the trained candidate. The existing lock covers both journals; use a private directory. Pauses count new baseline windows plus new trained physical blocks; the JSON report separates the two stages. Histogram accumulation and normalization are still replayed after interruption, as are source parsing and archive verification. The trained stage is sequential; this does not implement resumable histogram accumulation or global optimization. The v3 journal binds the exact baseline bytes, so fixed/adaptive policy changes or changed baseline compression cannot silently reuse it. Tests compare uninterrupted forced training, pause, complete replay, partial tail repair and corruption rejection across flat/paged section metadata and grouped archives. No measured speedup yet.

### Persistent complete training histograms

Checkpointed training now also creates `PATH.histogram`, a fixed 10,360-byte GXHT v1 snapshot. It binds the exact conventional baseline SHA-256, base journal configuration hash, declared count and physical block count. Its five 256-entry unsigned 64-bit histograms are serialized little-endian and protected by a final SHA-256. A complete histogram is synced through the existing native journal file primitive, then published without overwrite via a hard link from a private temporary directory. Recovery checks the exact length, configuration, baseline hash and checksum before normalization. The original verified baseline is still independently validated by the packer, and the final trained pass verifies every block/record; the histogram snapshot only avoids the separate histogram accumulation pass. The immutable normalized bank continues to be bound to the GXNJ v3 trained journal. Both files live under the base journal lock. Treat the checkpoint directory as private trusted state, not as an authenticated remote input; checksums are not signatures. A corrupt snapshot fails closed; deleting it after confirming no process owns the lock forces deterministic recomputation. Interruption before complete snapshot publication still requires a full histogram rescan. The CLI reports histogram_reused and histogram_blocks_scanned. No GHX archive wire change.

### Explicit-record GXST staging

Build with `ghx-edit --max-notes N chart.json stage-json chart.gxst`, then import using `--checkpoint chart.native-journal --stage chart.gxst`. Native GXST v1 uses the upstream event and footer grammar: one kind/section/length/payload event for every explicit note and section skeleton, source SHA-256, event SHA-256 and root SHA-256. Native creation preserves lexical note bytes; upstream Python canonical stages can be consumed, but Python may reject a native stage with noncanonical lexical note spellings. Stage creation verifies the full replay and ordered record/metadata digests before exclusive publication. It is a disposable local cache, not a signed provenance proof or a GHX archive; it can be larger than JSON and should remain private. Stage-bound recovery uses fork GXNJ v4 (upstream uses v3, already occupied by the fork's trained journal); base v1/v2 and trained v3 remain unchanged. The stage and original source are hashed before use and rechecked at pause/publication. No JSON note structural reparse is needed during recovery, though every stage event is read and validated and each archive record is independently verified. Trained checkpoints and histogram caching work with the same stage binding. No selective stage seek, global optimization resume or guaranteed speedup yet. Stage files must remain immutable during use. The builder closes and verifies its candidate before hard-link publication; unlike compression journals it does not promise fsync crash durability. No GHX wire change.

### Native GXSI v1 ordinal index

`ghx-edit SOURCE.json stage-index STAGE INDEX --target-bytes 65536` builds an upstream-compatible GXSI v1 table (196-byte header, 82-byte entries, 44-byte footer). `verify-stage-index STAGE INDEX` checks the full source/stage hashes, event boundaries and table. `stage-records STAGE INDEX BEGIN END DESTINATION` publishes a binary stream of ordinary GHX little-endian u32 section/u32 length + exact note bytes, in half-open physical ordinal range. The default verifies the complete stage against the table first. `--trusted-index` is an explicit immutable previously verified pair precondition; it skips the source and full stage scan and authenticates each selected chunk before emission, then rechecks its hash, syntax and coverage. The complete index table is streamed at open and searched on disk; no per-note index is retained in RAM. Output is transactional, no-overwrite, and failed extraction leaves no destination. Index target is 64 KiB, 1 MiB or 8 MiB; a single metadata event can exceed the target. Event byte metrics count selected intervals read twice, excluding table, root and optional full verification. GXSI remains a local cache, not a signature or GHX archive. Native lexical bytes may differ from Python canonical bytes. The independent Python struct/hash oracle tests exact table bytes, empty-section chunks, boundary ranges, corruption and missing source in trusted mode. No arbitrary-position compression restart yet; existing resume still replays the source/stage from the beginning. No GHX wire change.

### Native persistent indexed chunks (GXPF/GXPC v1)

`ghx-edit SOURCE.json prefix-import DESTINATION.ghx --stage STAGE --stage-index INDEX --workspace DIR --profile absolute --adaptive-blocks --block-size 8388608 --section-rows 128 --directory-groups 64` uses a private native workspace with a source/stage/index/settings-bound GXPF config, lock, and one independently committed GXPC file per GXSI chunk. Unlike the upstream Python prefix layout, this native implementation stores immutable length-framed ordinary BLK1 payloads per chunk, including empty chunks, rather than a single contiguous physical prefix plus row log. Each chunk has exact index binding, counts, body SHA-256 and a synced candidate published by no-overwrite hard link. Partial unpublished temporary files can be discarded after ensuring no writer is active; corrupted committed chunks fail closed. Repeat command to resume, optionally `--stop-after-chunks N` to pause after N new committed chunks. Each GXSI chunk starts a new compression window, so archive bytes may differ from normal import; interrupted and uninterrupted indexed runs must match. Existing chunks are checked without rereading their stage events during compression. Finalization decodes every retained frame, validates its raw SHA-256, note shape/order, reconstructs exact temporal bounds and reuses compressed payloads; the ordinary pack verifier independently replays the full GXST for expected note and section digests, rebuilds directory and section pages, and checks inputs again before publication. The initial port e83d886 failed compilation due to a conflicting prefix parameter name. It is corrected in the next commit. Trained models, persistent compressed index pages and global optimizer recovery are not supported in this path yet. File sync is not a universal crash durability guarantee. Workspace is private trusted cache state, not a signature. No GHX wire change and no note aliases.

### Parallel indexed chunk compression

`prefix-import --workers 1..4` parallelizes independent bounded input windows inside each missing GXSI chunk. The caller validates and streams the GXST chunk, launches at most four window compression tasks, and writes their exact BLK1 frames and digest in original window order. Workers do not touch files, journals, metadata or output. All futures are drained before the chunk footer and durable publication. The worker count is not part of GXPF settings because it does not change window boundaries or deterministic codec selection; an interrupted run may switch between 1, 2 and 4 workers. Existing GXPC v1 bytes and bindings remain unchanged. The retained stage still undergoes full final verification and directory/section pages are rebuilt. Each task holds up to max_block of input plus codec scratch and output; this is not a hard RSS bound. Tests exercise 4→2→1 recovery against fresh sequential output, full replay with 4 workers and invalid worker counts. No measured performance improvement claimed. Persistent compressed index pages remain pending.

### Persistent exact page compression candidates (GXPG v1)

`prefix-import --persist-pages` optionally stores the ordinary page encoder's results under `workspace/pages`. GXPG v1 binds the GXPF configuration hash, page kind (block JSON, block PGD1, section, directory group), physical page ordinal, exact raw length/SHA-256 and compressed bytes/empty sentinel, with a final SHA-256. A new candidate is synced and published by no-overwrite hard link under the existing workspace lock. A recovered compressed candidate is also inflated and compared to the exact reconstructed page bytes before normal selection/publication. Corruption or changed bindings fail closed; an absent candidate is recomputed. Existing GXPF/GXPC workspaces are compatible without migration; the flag does not change note boundaries or the archive layout. Counters describe compression candidates, not physical pages (block pages have two alternatives). Cache creation occurs during finalization, not during the initial chunk pass; interruptions during finalization can reuse already published candidates. Rows, offsets, section metadata, temporary spools, and root are still rebuilt; complete persistent spools are not implemented. Empty raw-winner sentinels and encoder choices are trusted local state, not authenticated proof of optimality. Full source and final archive checks remain mandatory. No speedup/RSS guarantee; extra files and syncs may cost more than compression. Tests cover uncached/cached byte equality, all four kinds, complete reuse, corruption and missing-candidate recomputation. No GHX wire change.

### Sealed complete finalization checkpoint (GXFC v1)

`prefix-import --persist-final` saves the fully assembled, not-yet-admitted GHX candidate in `workspace/final-candidate/chart.ghx` before independent archive verification. The 112-byte GXFC seal binds the GXPF configuration hash, exact archive length and SHA-256, with a final SHA-256. A private temporary directory holds a synced archive copy and seal; both become visible together by directory rename under the existing lock. Directory durability depends on the filesystem; incomplete unpublished directories are disposable. `--stop-before-validation` requires `--persist-final` and deliberately pauses after the checkpoint, without a destination archive. On resume the committed chunks are still checked, the seal is verified, a private output candidate is copied (not hard-linked to the workspace), and the complete GXST is replayed for independent expected record/section digests. The ordinary Reader/TemporalReader verifies every record and index, the exact layout and metadata, and the inputs/seal are checked again before no-overwrite publication. No Writer construction or page compression occurs on this recovery path. It saves reconstruction of all pages and spools only once a complete candidate exists; recovery of partly assembled spools remains unsupported. A corrupt sealed candidate fails closed; remove the checkpoint directory only after confirming the lock is not owned to rebuild. No signatures, speedup claim or GHX wire change. Additional disk space approximately one full GHX plus private output copy during recovery. Tests cover controlled pause, byte equality, zero page-cache operations on recovery, corrupted seal/archive and isolation of published output from workspace. The flags are optional and compatible with existing workspaces.

### Persistent bounded worker pool

The fork now shares a private WorkerPool across the ordinary writer, checkpoint writer, native prefix chunk compressor and ordered parallel Reader validation. Compression pools are lazy (one worker stays synchronous); the prefix pool spans all missing GXSI chunks and is released before finalization. Reader's parallel entry point retains its existing 16–256 MiB charged frame budget and FIFO drain. The pool bounds queued jobs, workers own their task inputs, packaged futures preserve exceptions, and destruction drains and joins outstanding tasks. Worker callbacks never publish records or mutate checkpoint/output files. The ordinary checkpoint path shares an immutable raw window with its ordered commit instead of making a second full window copy; encode/segment uses string views to avoid another unnecessary input copy. Prefix counters encoded_windows and worker_threads_started count only newly compressed windows and threads in that invocation. Complete recovery creates zero prefix workers. Existing cache and checkpoint formats are unchanged. Direct tests check worker identity reuse, exception propagation, continued use after a worker failure, and destructor draining; existing exact-byte/ordinal tests remain the main conformance gate. No hard RSS or measured speedup claim. The revision-8 progressive scale workflow now requests 4,294,967,297 explicit notes for this workflow change, includes the ordered admission page digest, and no longer automatically triggers for every reader edit. Manual scale options remain available.

### Resumable exhaustive optimizer (GXOP/GXOC v1)

`optimize-json --checkpoint-workspace DIR` retains each completed conventional/trained base and grouped candidate in a sealed private directory. GXOP binds source SHA-256, normalized search grid and encoding/cache policies; GXOC binds the exact deterministic candidate ordinal and layout, length and SHA-256. A complete candidate and seal are synced then installed together under a workspace lock. Recovery makes private copies, checks seals, and independently verifies full source record/section digests, root, layout and temporal bounds before using recovered candidates or rebuilding layout-reuse baselines. Winner selection and tie breaking are unchanged; no candidate is pruned. `--stop-after-candidates N` pauses after N newly saved candidates (including ungrouped intermediates), without publishing a destination. Counters checkpoint_saved/reused include intermediates; candidates counts eligible layouts considered, and paused output is not a valid chart. Complete replay performs zero compression/training passes, but still verifies every candidate. Worker counts can change; the source and normalized search cannot. All candidates are retained, so disk cost can be substantial. Partial individual candidates are not resumed by this path; the existing import journals remain separate. Use private trusted state, not as signatures. No GHX wire change or measured speedup yet. Graphical Linux editor smoke test of 59a0ce9 failed with exit 139; workflow now prints and retains editor logs on failure; root cause remains open.

### Fine-grained optimizer window recovery

`optimize-json --checkpoint-workspace DIR --checkpoint-windows` optionally attaches a native GXNJ v2 journal to each independently encoded candidate, with GXNJ v3 and GXHT v1 sidecars when independent forced training is required. The search uses the existing deterministic candidate ordinal in the journal path. Forced v2 mode is stable even when resuming with one worker; previous ordinary v1/v2 checkpoint selection is unchanged. `--stop-after-windows N` pauses after N newly committed baseline windows or trained physical blocks across the invocation, without publishing an incomplete archive. The report distinguishes paused_inside_candidate, checkpoint_windows_saved/reused and checkpoint_histograms_reused from whole-candidate counters. Complete sealed GXOC candidates take precedence and need no window journal replay. The feature is optional and does not change the search grid, tie breaking, archive wire or existing GXOP configuration. Layout-only reuse/reframing and training from a reused baseline still use the original candidate path, not a window journal; use --no-reuse to independently journal every full pack including training, at potentially greater computational cost. Original source checks and independent archive verification remain mandatory. Completed journals are retained for now, increasing workspace disk usage; this is not a storage optimization. Tests cover partial conventional and independent trained-base candidates, changes of workers 4/1/2, full search replay, exact winner bytes versus ordinary optimization, and invalid option combinations. No speedup claim.

### Optional cleanup of completed optimizer journals

`optimize-json --checkpoint-workspace DIR --prune-completed-journals` retires only the exact pending GXNJ/GXHT sidecars of a completed, independently admitted GXOC candidate. It can be enabled for an existing workspace or used with `--checkpoint-windows` from the start. Recovered candidates must pass seal and source checks before cleanup; newly committed copies must hash identically to the admitted output. All relevant sidecars are preflighted for regular-file status, exact header binding and no aliases or shared hard links. Active/stale locks and unexpected files fail closed, not removed; incomplete candidates retain their journals. The base is unlinked last and a repeated cleanup is idempotent. Cleanup takes place before the controlled whole-candidate pause. Reports count files removed and their logical bytes, not measured physical filesystem allocation. Complete GXOC archives and unrelated files are retained. The option is opt-in: default retention and existing journal/wire formats are unchanged. No guarantee against noncooperating workspace mutation or power-loss directory durability; use a private workspace. Regression tests exercise old workspaces, partial candidates, damaged seals, wrong journal bindings, lock refusal, exact byte metrics, idempotency and byte-identical winners. No automatic deletion of user source or final output. No change to GHX wire.

### Training checkpoints with reused compression baselines

With `--checkpoint-windows --checkpoint-workspace DIR`, the first trained candidate in each reused compression partition now checkpoints its histogram (GXHT v1) and trained physical blocks (GXNJ v3) even when the ordinary baseline is reused. It rebuilds only the conventional layout from the verified compressed baseline as before, verifies that layout independently against the source, then binds the trained journal to its exact full SHA-256 and immutable normalized model bank. The same shared histogram recovery routine handles independent and reused-base training. No conventional GXNJ file is needed in this path; the v2 header is a binding namespace only. The existing optimizer pause threshold and counters cover newly committed trained blocks; recovered complete candidates take precedence. Existing cleanup recognizes both trained sidecars without requiring a conventional journal. Later trained-layout-only reuse still copies exact verified payloads without recompression. No GHX wire or existing checkpoint grammar change. Tests pause within reused-base training, switch workers, reject corrupted histogram and trained journal, recover the bank and blocks, compare the winner against uninterrupted ordinary search and exercise cleanup. Rebuilding the conventional layout and independent source verification remain necessary; histogram accumulation itself cannot resume mid-scan. CI pending; no measured speedup claim.

### Shared exact candidate objects (GXOD v1)

`optimize-json --checkpoint-workspace DIR --share-candidate-objects` optionally stores new sealed candidates as a GXOD recipe and immutable SHA-256-addressed byte objects in workspace/objects. The eight-byte GHX header is inline; the contiguous compressed note region and the remaining metadata region are independently split into chunks of up to 1 MiB, allowing identical physical note streams across layout variants to share bytes. Objects are synced, compared byte-for-byte before reuse and published without overwrite. The recipe is streamed with a SHA-256 footer; the unchanged GXOC seal binds complete reconstructed archive length/hash and candidate settings. A private full reconstruction is checked before committing the recipe; recovered candidates are reconstructed and undergo the existing independent source/metadata/temporal verification. Old full-file checkpoints and new recipes can coexist and both remain readable without the opt-in flag. Complete candidates have either chart.ghx or recipe, not both. Optional journal cleanup remains supported. Counters track newly stored and reused object references/bytes, not net disk space; tiny compressed charts may incur recipe and filesystem overhead. No migration of old candidates, no object garbage collection, no protection against hostile noncooperating workspace mutation. An interrupted write can leave unreferenced objects; these are harmless cache data. The final output remains a self-contained ordinary GHX with explicit notes and no external dependencies. Tests independently reconstruct recipes, check exact SHA-256 and winner bytes, verify mixed workspaces, pause/recovery, corruption/missing objects and shared-byte accounting. No GHX wire change or measured speedup claim.

### Safe object-store collection

`optimize-json --checkpoint-workspace DIR --prune-orphan-objects` optionally collects unreferenced GXOD objects only after a complete exhaustive search and final winner verification. Every reconstructed recipe marks its exact referenced digest in a private disk-backed marker directory. The sweep rejects unknown candidate namespaces or malformed/corrupt referenced recipes, checks the entire expected candidate namespace, and preflights all canonical orphan object filenames, content hashes, regular-file status, alias and hard-link constraints. A private disk list records the proposed removals; each entry is checked again before unlinking. Unknown object filenames are retained. No sweep runs on deliberate pause or earlier verification failure. Existing full-file candidates and recipes coexist; no migration is required. The counters checkpoint_objects_pruned and checkpoint_object_bytes_removed report logical deleted object bytes only. Opt-in, cooperating private workspace only; not a guarantee against concurrent external mutation or filesystem crash. Tests cover two exact orphans, unknown file preservation, bad candidate namespaces, damaged recipes/orphan contents, idempotency, interruption and byte-identical winner. Marker storage scales with distinct objects on disk rather than an in-memory hash set.

### Confirmed 64-bit grouped scale gate

Run 48599531181 (59a0ce9) succeeded on 2026-12-10: revision 8/base 6, 4,294,967,297 individual records, 11,607 blocks, 2,509,092 archive bytes, 65,537 sections, 513 verified section pages, 524,289 disk-backed admission index pages. Ordered SHA-256 d442f7fe779ad2394e02e4f1da0514bac551fc6a0f41cd17712921ba2baf9aee; admission SHA-256 c7678b05fc6cc00f3ade3c9f8f7b093e7e4701761378b8ef45b0ff3a63b334da. Verified ordinals 0, 4294967294, 4294967295, 4294967296. Write/verify/admit seconds 8425.5/1380.75/1968.64. Synthetic extremely redundant input; not a general compression ratio. A 10-billion-record single-job extrapolation exceeds the 350-minute workflow limit, so staged scale execution is still required. Linux integration is pinned to Ubuntu 24.04 after a dependency-installation failure on Ubuntu 26.04.

### Staged 10-billion-record campaign

The grouped scale workflow now separates construction, independent record verification and gameplay admission into three jobs with independent 350-minute timeouts. The generator's ordinary all-in-one mode is unchanged. The new `--construct-only` mode intentionally reports valid=false and verified_notes=0; it is only a private campaign artifact with an expected ordered-record digest. `--verify-existing` uses an independent exact synthetic note oracle (section, timestamp, lane and duration spelling) on every record, checks section metadata, order, count and temporal structure, and never modifies the input archive. Both downstream jobs verify the same uploaded archive SHA-256 before and after processing; the record job additionally matches the construction digest. The workflow passes only when all jobs succeed. Small flat and grouped regressions run before construction, including exact byte equality, independent oracle and rejection of incorrect count/existing destination/conflicting flags. Pushes affecting this workflow/generator now request 10,000,000,000 notes; manual smaller counts remain available. Extrapolating the previous 4.29-billion run gives about 327 minutes for construction alone, close to the job limit: this is an estimate, not guaranteed. If construction exceeds the timeout, resumable synthetic construction or a separate partitioned construction/merge will be necessary. Admission is not full playthrough. No note multiplicity, no GHX wire change.

### Incremental training histogram checkpoints (GXHP v1)

Native checkpointed training now persists cumulative histograms every 128 physical baseline blocks (and at scan completion). A separate .histogram.partial journal has a 120-byte GXHP header binding exact baseline SHA-256, native configuration hash, total notes and physical blocks, plus header SHA-256. Each 10,288-byte snapshot contains the next block cursor, cumulative note count, 5x256 LE u64 frequencies and SHA-256. Resume verifies binding, cursor progression, arithmetic limits and monotonic frequencies; a truncated last snapshot is repaired while complete corrupted snapshots fail closed. Only uncommitted histogram work (up to 127 blocks in normal operation) is repeated. The baseline is reconstructed/verified as before and hashed before reuse/finalization; cached statistics are trusted local state, not authenticated evidence of optimality. Completed GXHT v1 bytes and normalized models are unchanged. After GXHT is durably published the partial journal is removed; recovery after an interruption in this transition checks both agree before removal. Both independent and reused-base optimizer training automatically use this helper; optimizer reports scanned/reused partial block counts. Import's new --stop-after-histogram-blocks N provides controlled testing and requires checkpointed training. It is not a training-block pause and does not publish an archive. Tests check exact snapshot framing, controlled pause, damaged complete record rejection, truncated tail repair, exact final GXHT and trained GHX bytes. No change to GHX wire, no measured speedup, no mid-block recovery. Private workspace only.

### Optimizer histogram pause budget

`optimize-json --checkpoint-workspace DIR --checkpoint-windows --train-models --stop-after-histogram-blocks N` pauses after N newly scanned physical baseline blocks across the invocation, independent of the window and candidate pause limits. Previously recovered blocks and complete histograms do not consume the budget. Both independently encoded and reused baseline training use the same remaining budget. A pause reports `paused_inside_histogram=true`, `paused_inside_candidate=true`, `valid=false`; no destination is published. The pause budget is not part of the immutable search configuration and can be changed or omitted on resume. This is a cooperative block-boundary pause, not a time limit, and does not avoid baseline verification or change GHX bytes. Regression tests compare resumed and uninterrupted output for both reuse modes.

### Streaming verification of shared candidate recipes

New shared candidate sealing and optional journal retirement verify GXOD recipes without materializing a throwaway archive. The verifier still checks the exact recipe extent and checksum, every object size and SHA-256, ordered reconstructed byte count and full archive SHA-256 against the admitted candidate. Recovery of a sealed candidate still materializes its private archive and performs independent record/metadata validation. The final winner checks and GHX/GXOD/GXOC bytes are unchanged. `checkpoint_object_verify_only_passes` and `checkpoint_object_verify_only_bytes` count completed verification-only passes and logical bytes streamed, including a separate post-publication pass before pruning where applicable. These bytes would previously have been written into temporary copies; they are not a measured physical disk or runtime saving. Private cooperating workspace assumptions remain unchanged.

### Inline archive hashing during shared candidate storage

For newly saved shared candidates, the GXOC archive SHA-256 is computed from the exact original bytes during GXOD object ingestion, including the initial eight bytes, instead of a separate complete source-file read. The admitted candidate is private and immutable under the cooperating workspace assumption. Every object is still read back and checked byte-for-byte; the completed recipe is independently streamed and its reconstructed SHA-256 compared with the ingestion digest before publication. Ordinary non-shared checkpoint copying and hashing are unchanged. `checkpoint_object_inline_hash_passes` and `checkpoint_object_inline_hash_bytes` measure completed ingestion hash passes and logical bytes that no longer require a separate input read. No archive wire or checkpoint recipe/seal change, no measured physical I/O or time gain. Regressions compare exact counters against the independent GXOD sizes and recheck full archive digests.

### Bounded verified object recovery cache

`optimize-json --checkpoint-workspace DIR --restore-object-cache-bytes N` optionally retains previously SHA-256-verified object payloads in an invocation-local LRU during sealed candidate reconstruction. Default zero disables caching. The payload budget and a 4096-entry bookkeeping limit bound retained data; one transient object of at most 1 MiB and container metadata are additional, so the budget is not a process-wide RAM limit. Oversized entries bypass the cache. Hits verify the path is still a regular file with the expected extent and unchanged modification time; each reconstructed archive still undergoes complete ordered SHA-256 and independent record/metadata validation. The cache relies on the private cooperating workspace's immutability contract and cannot detect same-size, same-timestamp external mutation after the first read; use the default uncached mode when that assumption is unsuitable. New candidate publication verification and orphan inspection always read directly from disk. No cache survives process exit. The option is not bound into the search configuration and changes no GHX/GXOD/GXOC bytes or candidate selection. Counters `checkpoint_restore_cache_hits`, `checkpoint_restore_cache_hit_bytes` and `checkpoint_restore_cache_peak_bytes` report logical reuse and peak retained payload, not measured physical I/O. Tests exercise disabled, undersized and useful budgets, exact archive equality and corruption rejection on a new invocation.

### Scan-resistant prefix admission for the recovery cache

When the optional restore cache is enabled, `--restore-object-cache-policy prefix` (the default policy) admits all fitting objects for archives whose total object payload fits the budget. For larger archives it admits only complete objects in the initial note region within the first budget bytes; suffix misses are verified directly without displacing retained objects. Hits at any position remain reusable and update LRU order. `--restore-object-cache-policy lru` selects the previous unrestricted admission policy. This is a deterministic admission heuristic, not a guarantee of higher hit rates for arbitrary workloads; no candidate is skipped and no GHX bytes change. The policy and byte budget may be changed between invocations. `checkpoint_restore_cache_bypasses` and `checkpoint_restore_cache_bypass_bytes` count verified misses not admitted when caching is enabled, including oversized objects. The payload/entry limits, immutability assumption, uncached publication and cleanup checks, and final independent validation remain unchanged. The regression suite compares both policies against an independent ordered recipe/cache oracle and checks byte-identical winners.

### Optional previous-reconstruction note-prefix reuse

`--restore-previous-prefix` retains one private hard link to the most recently reconstructed sealed shared candidate. A subsequent shared recipe can read its matching leading note objects sequentially from that private archive, independently rehashing each object against the current recipe. The first different object boundary or digest ends the attempt; normal object-store recovery handles the remainder. The original object path must still be regular and have the expected size. Full recipe and archive SHA-256, record and metadata validation remain mandatory. No extra RAM cache is required; one retained private archive can increase peak disk occupancy until the next successful reconstruction or invocation exit. This is opt-in and relies on the cooperating workspace's immutability contract: it does not reread matching original object files, so same-size external corruption of previously verified objects during an invocation may escape detection. It is incompatible with either cleanup option; publication verification always reads original objects. The default continues to use ordinary recovery. `checkpoint_restore_prefix_hits` and `checkpoint_restore_prefix_bytes` report objects read from the previous private archive rather than individual object files, not eliminated total byte reads or measured speedup. Regression tests derive the exact matching prefix from recipes and compare uncached, cached, and normal winners byte-for-byte. GHX/GXOD/GXOC formats remain unchanged.

### Reproducible sealed recovery benchmark

The dedicated Linux `tests/ghx_recovery_benchmark.py` and `ghx-recovery-benchmark.yml` build a single sealed 16-candidate workspace, then compare uncached recovery, ordinary LRU, prefix admission, previous disk prefix, and combined prefix/cache without rebuilding candidates. Each run verifies exact winning archive SHA-256, exact exported source SHA-256, all recovery counters against an independent ordered GXOD recipe oracle, and zero recompression. The workspace is hashed before and after the campaign. Wall time, GNU time peak RSS, sampled per-run disk peaks, persistent workspace occupancy, and medians are reported separately. Filesystem caches are uncontrolled; mode order rotates and the push smoke run has one repetition, so neither the smoke run nor a hosted runner proves a universal speedup. Manual runs offer larger note counts, repetitions and budgets; the report explicitly identifies whether any archive exceeds the selected cache budget. No wire format or engine behavior changes.
