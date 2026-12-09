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

Replace changes an exact note array, delete removes one record, append
adds one explicit record at the end of an existing section (including
an empty section), revert cancels a replacement/deletion. No automatic
sorting or grouping: edits may make a chart unsuitable for the current
globally ordered paged gameplay, even though GHX remains valid. The core
API supports clearing all pending operations. Original query results are
not an edited temporal index. Appended notes and moved notes are not
included in that original query; reopen the saved archive for a new index.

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
guaranteed. The entire chart is recompressed, but never materialized in RAM.
No claim of a fixed whole-process RAM limit: decoder, compressor workers,
index and metadata have separate budgets.

This is an experimental editor engine and CLI, not yet the normal chart
editor. All 20 native codec encoders are available through WriterOptions;
the GUI and direct JSON import/export remain separate work.
