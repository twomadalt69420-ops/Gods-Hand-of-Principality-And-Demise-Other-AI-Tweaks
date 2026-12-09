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
Existing game event IDs are 32-bit; more than 2^32 records are rejected.
Globally unsorted timestamps at double precision, rewinds, skips and
multipliers are rejected in this mode. A budget violation aborts the
session instead of dropping or combining records. The GHX format itself
is unchanged.

Build with GH_ENABLE_GHX=ON and run:
```sh
ghx-paged-play chart.ghx --max-active 2000000 --page-records 8192
```

This is a headless botplay diagnostic. The normal graphical game still uses
the existing resident loader; scripts, renderer, editor, replay and seeking
are not yet integrated. Tests compare statistics and events against
resident gameplay, including duplicate taps, overlapping holds and mines.
Physical IDs intentionally differ from sorted resident-array indexes.
No record-list approval or trillion-note capability is claimed.
