GHX v0.15 native reader and codecs 0–19, copied without changes from the owner's GHX repository commit `2d0c88ec596070b130b151f056557a972ff73270`.
https://github.com/deatuamae67-crypto/GHX---Gods-Hand-Extreme-Chart/tree/2d0c88ec596070b130b151f056557a972ff73270/native

The temporal reader from the same commit is now included. The fork adds `RecordAddress`, `PagePosition` and `TemporalReader::page` for bounded continuation inside a block. Other temporal functionality is retained.

Revision-3 reader and paged temporal directory support ported from upstream
5be9919434a2b5e5093eea6c80f769ebcd85fe73. Fork-specific verified-block
snapshots, exact editor transforms, JSON/event validation and resumable
physical record pages are retained. Codec extensions and paged writer
are separate integration tasks; this is not a complete upstream sync.

Codec implementation (IDs 0–23) synchronized verbatim with standalone
GHX ab5ee41be3e0247e4fc499251754a48de28f3f61: codec/encoder headers and
sources, raw_lzma.hpp and context_model.hpp. Fork-specific reader,
writer, temporal cursors and metadata/editor features are preserved.
The forced codec test independently constructs explicit raw records and
checks exact roundtrips for each supported ID, plus the absolute profile.
