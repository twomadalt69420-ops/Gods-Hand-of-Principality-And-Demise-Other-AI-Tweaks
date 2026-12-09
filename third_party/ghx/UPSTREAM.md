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

Codec implementation synchronized to standalone 71d28b8e5f2e875141fbee4934afc5461d2b5719. Forced standalone block roundtrips now cover IDs 0–26; the trained-model decoder (27) requires a manifest model bank and is not yet admitted by the fork's archive reader. Revision 4/5 header integration is separate.

Section-paged revision 6/7 reader synchronized to standalone ad9a3481154093d7457dc7775f7d1f236d0e448d. Retains the fork's addressed visits, verified raw buffers, SAX note validator and integer bounds. Separate section directory and one-page cache; full admission checks unused pages. Low-level temporal queries support 6/7, while resident import, gameplay and editor explicitly reject until their metadata adapters are implemented. No revision 6/7 writer yet.

Codec/encoder implementation and helper headers synchronized to standalone 1637184a80e2feee028666b51d3b86d7d9625417. Adds codec 30 exact higher-order predictors, upstream decoder entry bounds and checked training arithmetic. Compatibility aliases preserve existing fork callers. Standalone archive revision 8 grouped directories are NOT integrated by this codec-only change; existing fork reader/writer, section paging, temporal cursors and verified record visits remain intact. Codec-level tests cover polynomial/duplicate heads, previous Absolute profile and uint64 normalization limits.

Revision 8 grouped directory reading ported from standalone 1637184a80e2feee028666b51d3b86d7d9625417. Wire revision 8 is distinguished from base layout 4–7; full group-table SHA-256, every group payload and canonical page extent are checked at admission. Existing verified snapshots, addressed records and section-page validation remain. Native grouped output is not implemented in this change. Independent fixtures cover all base layouts and group widths, cross-group queries and corrupted last groups.

Security changes from standalone 3c6be034309e3eae16f16772c439699f59ff2d0b: validate the entire trained model bank on every direct trained decode; apply the upstream RapidJSON 1.1.0 stack-pointer compatibility fix to build-local headers. Dedicated Clang ASan/UBSan/libFuzzer workflow covers codec, model bank, archive and JSON input with bounded corpora. Fork-specific archive and JSON harnesses use the actual reader APIs, not unsupported standalone hierarchy/edit-plan interfaces. Fuzz results from the standalone repository do not certify the fork.
