Native encoder and writer copied from GHX v0.15 commit `2d0c88ec596070b130b151f056557a972ff73270`. The fork's existing temporal pagination extensions are retained.

Encoder updated to standalone ab5ee41be3e0247e4fc499251754a48de28f3f61
(codec 20 higher-order context, 21 raw LZMA2, 22 compact column substreams,
23 patched residuals). No note multiplier or deduplication added.

Encoder synchronized to 71d28b8e5f2e875141fbee4934afc5461d2b5719, adding compact directory codec 24, cross-column codec 25 and preset model codec 26. Archive-level model banks and compact headers require separate integration. No physical records are aggregated.

Codec/encoder implementation and helper headers synchronized to standalone 1637184a80e2feee028666b51d3b86d7d9625417. Adds codec 30 exact higher-order predictors, upstream decoder entry bounds and checked training arithmetic. Compatibility aliases preserve existing fork callers. Standalone archive revision 8 grouped directories are NOT integrated by this codec-only change; existing fork reader/writer, section paging, temporal cursors and verified record visits remain intact. Codec-level tests cover polynomial/duplicate heads, previous Absolute profile and uint64 normalization limits.

Native revision 8 directory emission ported from 1637184a80e2feee028666b51d3b86d7d9625417, using bounded page/entry/body spools. WriterOptions::directory_groups is 0 for ungrouped or 16/64/256 for grouped compact layouts; grouped imports and trained candidates retain the requested width. Graphical editor and CLI apply preserve source grouping by default; CLI --directory-groups 0 explicitly converts to ungrouped, and the C++ save API uses the supplied option. Ordered record and section digests plus independent admission remain mandatory before publication. This does not yet add whole-file automatic comparison of group widths or a payload-only reframing command.
