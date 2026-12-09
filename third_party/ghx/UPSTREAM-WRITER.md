Native encoder and writer copied from GHX v0.15 commit `2d0c88ec596070b130b151f056557a972ff73270`. The fork's existing temporal pagination extensions are retained.

Encoder updated to standalone ab5ee41be3e0247e4fc499251754a48de28f3f61
(codec 20 higher-order context, 21 raw LZMA2, 22 compact column substreams,
23 patched residuals). No note multiplier or deduplication added.

Encoder synchronized to 71d28b8e5f2e875141fbee4934afc5461d2b5719, adding compact directory codec 24, cross-column codec 25 and preset model codec 26. Archive-level model banks and compact headers require separate integration. No physical records are aggregated.
