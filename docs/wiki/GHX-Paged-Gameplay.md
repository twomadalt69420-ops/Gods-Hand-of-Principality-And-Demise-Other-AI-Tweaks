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
