# Experimental incremental gameplay

The forward-only headless adapter uses the verified GHX temporal reader and
the existing Session judgment code. It preserves one gameplay Note per
record and fingerprints every page during admission, then validates it
again during consumption. Startup performs bounded full passes for exact
record count, key inference, type tables and side totals. The original file
must remain immutable. Resolved old notes are compacted, remapping active
and overlapping hold indexes. Pending notes and active sustains are kept.

Default lookahead 2000 ms, retention 500 ms, compaction interval 250 ms,
8192 page records, 2 million active records, 1 billion admission budget.
The active record cap is not a process RAM cap; the cache, metadata,
temporary remapping, event queue and timing samples also consume memory.
Gameplay note and event IDs are now uint64_t. Active lane indexes remain bounded. Admission and index budgets still limit actual supported sizes; this is not a trillion-note validation. Legacy scripts still use double-valued IDs and resident indexes.
Globally unsorted timestamps at double precision, rewinds, skips and
multipliers are rejected in this mode. A budget violation aborts the
session instead of dropping or combining records. The GHX format itself
is unchanged.

Build with GH_ENABLE_GHX=ON and run:
```sh
ghx-paged-play chart.ghx --max-active 2000000 --page-records 8192
```

The command above is a headless botplay diagnostic. The normal graphical game still uses
the existing resident loader; scripts, renderer, editor, replay and seeking
are not yet integrated. Tests compare statistics and events against
resident gameplay, including duplicate taps, overlapping holds and mines.
Physical IDs intentionally differ from sorted resident-array indexes.
No record-list approval or trillion-note capability is claimed.


## Experimental graphical frontend

Build with GH_BUILD_GAME=ON and GH_ENABLE_GHX=ON, then run:
```sh
ghx-graphical-play chart.ghx --botplay
ghx-graphical-play chart.ghx --audio Inst.ogg
```

This separate desktop executable uses the engine's Session judgement and
the paged source directly, without resident Chart.notes or a full script
note reference vector. Four-key manual practice uses D F J K. Other key
counts are supported in botplay. Audio is optional, uses raylib's streaming
music API and the chart offset; it is not the normal game's mixer and has
not been validated for timing accuracy. It renders pending heads and clipped
sustains from active lanes, with a 40,000-primitive-note submission budget
per frame. The budget limits visuals only and reports omissions; judgment
still processes each record. Dense overlapping graphics may look merged,
but records and scoring are not merged. Actual rendering FPS and audio
latency on large real charts remain unmeasured.

The Windows experimental package includes the additional executable after
CI passes. Linux CI runs a silent deterministic smoke test in Xvfb.
No scripts, chart events, replay, menu integration, record submission,
mirror or editor support in this frontend. Ordinary game behavior stays
resident; it shares the widened internal note ID representation, which
may increase memory per active note.

## Classic Freeplay integration

In GHX-enabled desktop builds, ordinary Freeplay automatically uses verified temporal pages for GHX charts. The library prepares metadata and the verified source asynchronously; PlayState adopts it into its existing Session, mixer, renderer and controls. The resident Chart.notes vector remains empty. The viewport determines the lookahead and retention, limited to a 30-second lookahead. Restart resets the page cursor and verifies record fingerprints on consumption; it does not accumulate old judgment. Timestamped input uses the frame's monotonic paging clock and the original event timestamp for judgment. Resolved sustains remain until their end leaves the retention window.

This mode remains experimental practice with no mirror, saved scores or replays. Unsupported events are rejected; see the limited Psych compatibility below. Incompatible mirror charts are rejected; editor previews, story, render mode and replay retain the conventional loader. Note rendering reuses existing lane drawing, including its visual density reduction. The original data and judgment are not aggregated. The admission limit remains one billion records by default and the active cap two million; very dense charts may exceed the cap and fail explicitly. A full real-chart stress test and scripting integration remain outstanding.


## Bounded Psych compatibility (experimental)

The library validates embedded chart events and separately loaded events.json
against an explicit whitelist. Add Camera Zoom, Change Scroll Speed, Change
Song Name, Credits Popup, Windows Notification and supported native Psych
camera, character, animation and audio events are permitted. Arbitrary Set
Property, unknown custom events and note multiplier values other than 1
are rejected. A multiplier of 1 is a no-op. Speed changes must be finite
and positive; admission computes the smallest multiplier across all events,
and reserves the largest required viewport (maximum 30 seconds).
Events with malformed or unsupported semantics are not general script
commands. The legacy event parser still has its existing permissive
interpretation of event layouts.

Psych scenes are enabled when a supported event needs one, or when the
chart explicitly sets the JSON boolean song.ghxPagedScripts to true.
Without that opt-in no Lua/HScript files are run. Adapted scripts may use
the regular scene API, callbacks and read-only notes group. In paged mode:

* ghxPaged is true; ghxTotalRecords is an exact decimal string.
* notes.length is a snapshot count of resident notes in the current window.
  The list is ordered by physical record ID and rebuilt when paging advances.
  Group indexes are ephemeral. ghxRecordId gives the exact ID as a string.
* unspawnNotes.length is zero, with a warning on access. There is no global
  unspawnNotes array and onCreate has no resident note window.
* eventNotes is read-only. Note group writes, script-created events,
  rewinds, script score/combo/miss changes, practice/botplay changes and
  direct scroll speed changes are disabled. Script endSong cannot finish
  before all notes are resolved. Existing numeric callback IDs still
  use Lua numbers; ghxRecordId avoids their precision limit.
* Standard resident Psych behavior is unchanged outside this mode.

This is not a full compatibility layer for arbitrary Psych mods. Only
scripts written for this window contract should opt in; scripts expecting
to modify every unspawned note cannot yet be supported. Scene/script
resource allocations are not bounded by the GHX cache budget. Script
execution itself is not a security sandbox. No record submission is
enabled, and the original GHX remains unchanged.

## Temporal navigation API (headless)

GhxGameplaySource now stores a verified continuation token, first physical
ordinal, maximum start time and hash per gameplay page. For globally ordered
charts seek uses binary search over page maxima, then reloads and verifies
the selected page before choosing the first head at or after the target.
Duplicate timestamps are not split by the seek boundary. Index memory is
charged against the existing index budget. Internal continuation tokens are
not a public serialized format and must not be supplied by untrusted inputs.

GhxPagedSession::seekPractice resets judgment and skips all earlier heads
unjudged, including sustains whose heads precede the target. It reports the
skipped count separately from loaded notes. The original totals remain
unchanged; no hit or miss is fabricated. This is intentionally different
from checkpoint restoration, which preserves actual active sustains, score,
held inputs, lane cursors, timing samples and all other Session state.

saveCheckpoint requires a completed frame and an empty event queue. One
in-memory checkpoint is retained; restoreCheckpoint reloads the verified
source page and restores the Session and continuation state exactly, then
returns the restored clock. Repeating the same inputs/frames reproduces
the judgment. Memory cost includes one additional bounded Session (active
notes, timing samples and bookkeeping), not a copy of the complete chart.
Not a persistent save format. A checkpoint does not restore mixer, scene,
script, or renderer state; normal Freeplay still disallows arbitrary seek
and rewind. No ranking or replay submission is enabled.

The read-only crossingAt(target) query uses the prefix maximum sustain end
and verifies each selected page. It returns physical IDs of sustains with
head < target < end (strict boundaries), in archive order, with a default
65,536-record budget. It restores the source continuation and current page
on return, so a query does not consume gameplay records. The query may
scan many pages if a very long sustain crosses them. It does not create
judgment state or assign synthetic hits. The headless CLI exposes practice
seek and crossing sustain count with:

```sh
ghx-paged-play chart.ghx --seek-ms 30000
```

Classic event-free GHX Freeplay exposes GHX -10 seconds / +10 seconds in
the pause menu after the song starts. Both actions reset score, held input
and classic presentation and start a new practice attempt at the target.
They are not checkpoint rewinds. Psych scenes and charts with events do
not expose these options; scene/mixer/script checkpoint restoration and
an arbitrary graphical timeline control remain future work. The graphical
menu path still requires interactive validation.

The graphical CI's Psych-script fixture uses `--automation-wall-clock` to
select the mixer's existing steady-clock fallback during bot autoplay. A
virtual ALSA null sink can consume audio far faster than wall time, skipping
an entire short fixture before Lua's first frame. The test still executes the
normal Freeplay, paging, Psych callbacks, and exact judgement path; it does
not test synchronization against a real audio device. The separate ordinary
Freeplay mixer smoke test remains unchanged. This option is restricted to
non-rendering bot autoplay; it is not an ordinary gameplay setting.

The gameplay page fingerprint index now spills to a session-local anonymous
file instead of rejecting an archive solely because its page index exceeds
RAM. Its separate GhxPageOptions::gameplayIndexBytes budget defaults to 32
MiB (zero forces disk); temporal index/cache budgets remain independent.
Seek and crossing-sustain search binary-search the same fixed-width entries,
and each gameplay page still checks its SHA-256 fingerprint and ordinal.
Temporary disk exhaustion or I/O errors fail admission/read rather than
silently dropping integrity checks. The index is not persistent and does
not allow skipping the initial full validation on reopening.

Diagnostic `ghx-paged-play FILE --admission-only --max-notes N
--gameplay-index-bytes 0` measures full gameplay admission without simulating
frames. The scale workflow tests this forced-disk route on 100M synthetic
records, then runs the existing exact JSON roundtrip and edit checks. Only
generated JSON intermediates are deleted after their digests have been
checked/retained; archives and reports remain. This is not a real-time
100M-note gameplay test, and it does not lift the active-note cap.

Gameplay page fingerprints and raw lane/type statistics are now built in
the mandatory temporal admission traversal via physical addresses and raw
byte offsets. The subsequent mapped-note totals pass still verifies every
page fingerprint, including page boundaries and global ordinal count.
The separate metadata reader and an additional raw query pass are removed.
No trust of unverified embedded indexes is introduced.

An opt-in `GhxPagingConfig::adaptiveLookAhead` / CLI `--adaptive-lookahead`
permits deferring only optional future notes when the active cap is reached.
The largest configured judgement window (scaled by rate) remains mandatory.
No notes are skipped or combined; the source cursor stops at the first
unloaded record and retries later. Dense required notes still fail explicitly.
The default graphical gameplay remains strict because adaptive lookahead may
shorten the visible/script window. Checkpoints retain the diagnostic counter;
pressure-triggered compaction runs at most once per prepare call.

Native extreme-scale benchmark (manual Actions workflow): `ghx-scale-generate
NEW.ghx 1000000000` writes every note through Writer::append, with no massive
intermediate JSON. It verifies all records and the exact ordered SHA-256,
then atomically publishes the archive. `ghx-paged-play --admission-only`
can measure gameplay admission separately. The workflow offers 10M, 100M,
and 1B synthetic records; it uploads metrics only, not the archive. The
1B run is not automatic, and this test does not certify JSON conversion
or real-time gameplay at that scale. The generator is capped at 1B for
this benchmark and checks free disk space periodically.

Overlapping sustain completion and manual release use stable linear
compaction of background holds instead of repeated vector erasure. Each
hold still receives its individual health effect and event in the original
order; no sort, aggregation or multiplicity is introduced. This also applies
to resident charts through the shared Session implementation. A regression
fixture exercises 20,000 coincident sustains with 64-bit physical IDs in
both bot completion and manual release. This removes quadratic element
movement on mass completion, not the linear per-hold work of each frame.

Paged manual input advances its cursor past an already resolved prefix and
uses a lower bound to find the start of the hit window. Overdue pending
notes are not removed from the judgment cursor and still generate misses.
Repeated inputs on coincident heads retain one event per individual note.
A regression exercises 20,000 such inputs without intermediate updates,
plus an overdue pending note that must still miss on the next frame.
This is not a reduction in the number of input or judgment events.

Paged compaction now bounds the discard scan to heads before the cutoff.
Only active/background hold references are remapped; the former full-size
size_t remap array per lane is gone. Future suffix entries move together,
physical note order and background-event order stay unchanged. Maximum
sustain length is recomputed only when a removed record held the maximum.
A sparse-remapping test compares full event traces and IDs with an
uncompacted copy across overlapping holds and future heads.

Paged viewport/script queries now have a conservative maximum-endpoint
index (one double per group of 256 resident lane records). Groups wholly
before the requested interval are skipped, with exact boundary tests still
applied to individual notes. Append and compaction maintain the index.
Mutable lane access disables the optimization for that lane for the rest
of the session, preventing stale endpoint metadata from hiding records.
The ordinary resident renderer is unchanged by this index. Regression
compares indexed and unindexed view/script results before/after compaction.

The graphical sustain pass also skips wholly expired endpoint groups when
no per-note visual modifier is present. It uses twice the normal offscreen
margin as a conservative threshold, retains the original per-note pixel
checks and clamps the skip to the original viewport boundary. Head drawing
and modified-note rendering are unchanged. Changes to the native-scale
workflow itself now trigger its 1B run on main; manual runs remain available.

The graphical event consumer recycles normal vector capacity across frames,
releasing unusually large bursts after consumption rather than retaining two
large buffers. Callback timing and event order remain unchanged. The separate
headless `ghx-paged-play --stream-events` diagnostic delivers each judgment
event synchronously to a read-only visitor without storing a frame event
vector. It reports exact event count and peak queued events; default mode
still uses the vector. A throwing visitor invalidates the paged session.
Streaming is deliberately not used for graphical/Lua dispatch because those
callbacks expect completed-frame state. Tests compare all fields and IDs
against the queued mode and verify checkpoint and failure behavior.

Headless `--event-digest` computes SHA-256 over canonical little-endian
frame timestamp and every field of each individual judgment event, without
hashing struct padding. The dense event benchmark independently creates
100,000 identical player sustains, compares queued/streaming digests,
score, counts and peak queued events, and measures native process RSS.
The report is uploaded by Linux integration CI. No event is combined or
omitted. This benchmark measures simulated judgment, not real-time FPS.

Native paged gameplay submits hitsound requests in batches of at most 128
under the mixer lock, reducing lock acquisition overhead. Every event still
submits its own request in original order with count=1; existing mixer
same-sample acoustic summing and voice/backlog limits are unchanged. The
Psych route deliberately retains individual calls. Offline regression
compares sample-identical PCM in all three audio modes for 100,000 requests,
including out-of-order timestamps, duplicate samples and both sides.
Real-time device scheduling can differ and is not certified by this test.

The synthetic native generator accepts up to 10B records (a diagnostic
cap, not the format limit). It caches eight JSON spellings per timestamp
but still invokes append and hashes every physical record individually.
The manual native-scale workflow adds 2^32+1 and 10B selections to exercise
real large ordinals and raises its timeout to 350 minutes. Automatic push
trigger is removed after launching the original 1B run, avoiding repeated
expensive jobs. These larger selections are untested; no guarantee of CI
runner disk capacity, execution time, or graphical admission is implied.

Desktop admission is configurable via GHX_MAX_NOTES (positive uint64),
for normal library gameplay and native editor; the prepared source's
verified count is honored by PlayState, and editor GHX saves use its
admission limit. Default remains 1B. Local active/page caps are unchanged.
Legacy graphical int beat/step/section and duration-label boundaries are
explicitly checked, rather than allowing overflowing conversions. Native
note IDs are uint64; opted-in Lua numeric callbacks refuse counts whose
last ordinal exceeds 2^53. These checks do not raise the graphical time
range itself and do not imply support for all uint64-sized archives.

Beat, step, countdown and synthetic section counters in PlayState now use
signed 64-bit values, as do stage/icon/Psych beat callbacks. Duration labels
format 64-bit seconds. Clock conversion rejects non-finite/out-of-exact-double
values; the upper clock index remains 2^53 minus safety headroom, not the
full int64 range. Actual chart section lookups still use int and are guarded.
Stage's decorative hash reduces the beat to its bounded local input. Native
note identity and page budgets are unaffected. This does not certify
extremely long audio streams or real-time playback beyond existing limits.

Background sustain references now use native size_t lane-local indices;
compaction no longer narrows remapped indices to uint32. The active-hold
signed sentinel and resident size are checked on paged append. Existing
active-note resource caps remain intentionally unchanged. On x64 the wider
reference can increase the background-hold entry size; no memory savings
are claimed. A regression crosses the actual UINT32_MAX physical ordinal
boundary while resolving overlapping holds and compacting a copied session.
Generator-only changes also trigger the integration smoke workflow.

The gameplay source now supports exact physical ordinal lookup through the
verified RAM/disk page index, independent of coincident timestamps. Native
scale admission additionally reads and verifies the first/last records and
all available ordinals surrounding UINT32_MAX (`--verify-ordinals`).
The workflow change starts a 2^32+1-record synthetic run. MSVC regression
executables with many local Session snapshots receive a 16 MiB stack and
flush diagnostics immediately; this addresses a plausible Windows stack
limit, but the prior exit-code-1 failure had no diagnostic and its root
cause remains unconfirmed until a new Windows run passes.

Gameplay admission and page loading now reuse a thread-confined JSON DOM
scratch object across individual records. It preserves the same parsing and
numeric checks, with no change to physical identities or fingerprints.
Paged temporal prefetch reuses the admitted reader instead of reopening
and scanning the complete directory for each block. This trades parallel
prefetch for lower directory overhead on revisions 3–5; flat multiworker
prefetch is unchanged. Actual performance benefit requires measurement.

Gameplay admission now derives player/opponent and normal/mine counts in
its mandatory full verified traversal. The same reader exposes metadata
before that traversal; fixed histograms for each focus side and raw lane
are projected through the final inferred key configuration. This removes
the entire second full query/decode/map pass, not any record validation.
Every raw block and ordered record is still verified on admission; pages
are fingerprint-checked when actually loaded. Histograms are summaries,
never chart records or judgment multiplicities. Tests compare independent
resident imports and actual page records for inferred/asymmetric/v1 key
mapping, types, sustains and revision 4/5 sources. Runtime speedup is not
yet measured. Metadata remains resident and resource limits still apply.

The admission comparison workflow builds the pre-single-pass baseline
3332d43 and the current implementation with identical Release flags on
the same Linux runner, verifies one shared 10M explicit-record archive,
and alternates three admissions of each binary. It reports median times,
peak RSS and exact ordinal/count checks; no required speedup threshold is
assumed, and the archive digest is checked for mutation. The result is a
synthetic admission benchmark, not graphical FPS or universal performance.

The block reader uses a reusable RapidJSON SAX parser for ordinary note
arrays of three numbers and optional scalar metadata; complex records
fall back to the original DOM validator, including nested duplicate-key
and depth checks. Both paths use the same strict encoding/numeric flags.
Exact temporal bounds are accumulated during the validated record loop
for indexed revisions 3–5, eliminating the extra raw framing traversal.
Verified reusable block snapshots retain those exact bounds for the writer.
Unindexed/legacy blocks still compute bounds when required. Regression
covers exact high-precision endpoints and malformed simple/complex notes.
No format changes, note deduplication or weaker checksum verification.

Exact bounds accumulation uses checked signed int64 arithmetic for blocks
of ordinary integer timestamps/durations. On decimal/exponent tokens or
endpoint overflow it promotes the three extrema to the existing arbitrary
precision decimal representation and continues without rounding or
replaying records. Integer syntax is checked; the original strict note
validator remains mandatory. The temporal cache now takes ownership of
the reader's verified decoded raw buffer rather than rebuilding framing
through one callback per record. Neither optimization changes wire bytes,
record identity, count, cache budget, or block/hash verification. Tests
cover INT64_MIN/MAX, endpoint overflow, mixed precision, negative/zero
durations and byte-identical cache materialization across revisions 1–5.

The low-level temporal and engine page-source APIs expose revision, section
count, page count, rows per metadata page, and exact section-page JSON for
revision 6/7 without constructing a full section array. The diagnostics
`ghx-pages FILE --sections` and `ghx-pages FILE --section-page 0` require
full admission before returning metadata. Tests interleave page metadata
access with suspended physical note pagination. This is diagnostic/API
support; graphical gameplay/editor still refuse revisions 6/7 until their
metadata consumers are adapted. The current reader retains one metadata
page, but parsing and returned copies add overhead within that page.

Revision 6/7 paged gameplay now consumes authenticated section pages before
record admission, using the same Psych section interpretation as flat
charts. It does not construct an expanded root manifest. Interpreted
SectionInfo, tempo, focus and extras remain resident under a 64 MiB default
logical charge budget (GhxPageOptions::sectionMetadataBytes), not a process
RSS guarantee; signed engine section indexing is also enforced. Actual
notes stay individually paged. Tests compare flat and paged metadata,
BPM changes, section duration, focus, flags, asymmetric/inferred keys and
individual mapped notes, and reject unused-page corruption. Resident
import and editor still refuse rev6/7. This is not yet a fully disk-backed
section timeline.

Desktop `GHX_SECTION_METADATA_BYTES` and headless `--section-metadata-mib`
configure the resident interpreted metadata charge separately from the note
admission and cache budgets. Admission diagnostics report section count.
Cross-platform tests compare exact judgment trace digests for flat vs
section-paged versions (including trained codec 27 and BPM/flag changes).
Linux graphical CI also exercises a revision 7 song through the regular
library and PlayState with the existing deterministic automation clock.
These checks do not imply arbitrary section counts fit in RAM.

Opt-in native disk section timeline (`GHX_DISK_SECTIONS=1` desktop or
`--disk-sections` headless) for revisions 6/7 stores interpreted section
rows and tempo changes in anonymous fixed-width disk indices. It shares
immutable ownership across chart copies; binary searches support beat,
BPM, inverse beat, focus and section lookup. Note mapping retains the
individual flags and physical IDs. No full resident section/tempo/focus
vectors are retained in this mode. It intentionally refuses Psych scripts
and Psych-triggering events (including external events) and crossFade
section metadata; raw extras remain in the archive and editor. The resident
path remains default. Section counts remain signed-int-indexed. Disk
space, page parsing, OS caches and other budgets remain necessary.

The million-section benchmark generates a deterministic JSON chart with
one explicit note every 1024 sections plus the last section, varying BPM
and focus. It imports revision 6, compares native resident and disk
admission on the same immutable archive, and reports peak RSS and time.
`--verify-timeline` hashes section fields and clock/focus queries sampled
at exact boundaries and nearby times, including inverse beat conversion.
It is a sampled timing comparison, not exhaustive verification of every
possible query. Integration CI also runs a 10k-section smoke test and
normal graphical autoplay with the disk timeline enabled.

Disk timeline Psych integration: adapted section initialization, callbacks,
camera movement and alternate-animation lookup to the common accessors.
CrossFade is a per-row interpreted boolean, read on demand rather than a
resident dense bitmap. The prior blanket refusal of Psych-triggering
internal/external events is removed; the existing GHX script opt-in and
event whitelist still apply. The paged GF-majority behavior is unchanged
(no full resident note scan). Arbitrary extras remain in archive pages;
this runtime timeline exposes only fields interpreted by gameplay.

Disk section and tempo searches cache their last exact half-open interval,
with independent time/beat caches; repeated frame queries avoid binary
search and file seeks. Exact boundaries, backwards and repeated lookups
remain covered by tests. A revision 7 graphical fixture exercises the
existing restricted GHX Lua window, internal/external events, CrossFade
flags and section callbacks with short sections. Full Psych compatibility
is not implied; the existing supported-script restrictions still apply.

### Wide section lookup ordinals

Section lookup, camera dispatch, CrossFade and the Psych section callback now use signed 64-bit ordinals, retaining -1 as the before-first sentinel. The section-paged admission count no longer has the signed 32-bit ceiling; the current archive's unsigned 32-bit note section field and writer limits still apply. The test suite uses a synthetic timeline above INT32_MAX to check dispatch without allocating billions of sections. This is not a physical billion-section benchmark, and 32-bit host index/offset limits remain separate.

Disk index logical sizes, binary-search bounds, page ordinals and checkpoint page addresses are now uint64_t even on 32-bit hosts. Memory budgets and page-local buffer positions remain size_t. The spool checks the maximum representable file length using the platform's seek offset type before appending, and checks multiplication before computing offsets. Tests exercise virtual section ordinals above UINT32_MAX and checked byte offsets beyond the 32-bit address space without writing a multi-gigabyte file. The native GHX section field is unchanged; no archive-format limit is lifted by this internal migration.

### Hierarchical disk index lookups

Each spilled session-local index now retains a sparse table of exact records (initial stride 256, doubled by discarding alternate fences when the table fills) and one aligned contiguous read block. The independent auxiliary bounds are 64 KiB for fences and 8 KiB for read data per index for the current POD record types, plus container/allocator overhead. A zero resident index budget still forces the full index onto disk. Searches first partition the fences, then binary-search the exact remaining interval; duplicate values, empty prefixes and full prefixes remain exact. The sparse table is built during append/spill and does not change archive records, physical note IDs or authentication. The regression compares identical partition counts and measured fread calls against a single-record disk baseline, exercises forced coarsening and checks a minimum 4x reduction in read calls on that synthetic workload (not a universal wall-clock speedup). Existing timeline locking and gameplay thread confinement remain in force.
