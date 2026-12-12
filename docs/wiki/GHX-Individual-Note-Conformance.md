# GHX individual-note conformance policy

## Supplied rule text

The project owner supplied these leaderboard criteria on 2026-12-12:

> no note repeating
> notes can not be repeated in a way that copies it multiple times over even if the engine processes them legitimately
> which means every single note needs to be individually processed and saved.
> BUT
> regular compression and extremely optimized binary formatting isn't excluded.

This is a user-supplied rule, not a decision issued by a leaderboard administrator. The following is the project's conservative structural interpretation; acceptance is not established by this document.

## Restricted profile

For a GHXO v3/v4/v5 archive, all note frames must be corresponding tags 54/GHE4, 55/GHE5 or 56/GHE6 allowed by that version. Each exact dictionary key is a section and note byte string. Each occurrence has its own positive-width fixed binary ID in a packed page, including identical consecutive notes and singleton dictionaries. There is no chart-level repeat, multiplicity, copy-sequence, procedural generator, or shared-page reference operation. Page offsets must strictly increase; all pages have their own physical encoded bytes.

Ordinary generic compression of the dictionary or the packed ID bytes is separate from the chart grammar. The generic inverse produces an exact bounded byte stream with zero padding, and the explicit decoder consumes one ID per note. The grammar's row count determines the extent of the ID stream, not how many times a note should be copied. A dictionary reference resolves one occurrence, never multiple occurrences. Encoder-side caching copies physical compressed bytes to the archive and does not create shared-page references.

GHE4–6 require at least one logical bit per ID before generic compression. A whole compressed archive can be smaller than one physical bit per note. This policy does not certify conventional GHX or GHXO v1/v2, including entropy codecs 43–53, even if they are losslessly reversible. It does not claim that every possible optimized format outside this conservative profile is disallowed.

## Reproducible evidence

Build the existing research executable and run:

    ghx-embedded-ordinal-research-test --verify-individual-notes ARCHIVE EXPECTED_NOTES EXPECTED_RECORD_SHA256

The digest must come from the trusted original ordered records (not merely the archive under review). SHA-256 input is, for each record, little-endian uint32 section, little-endian uint32 note byte length, then exact original note JSON bytes. Command fails on nonstrict profile, invalid frame, mismatched digest/count, insufficient explicit coverage, or failed full validation. Successful output contains version, notes, actual extracted IDs, actual logical ID bits, actual decompressed packed bytes, physically visited pages, blocks, archive bytes and ordered record digest.

No gameplay traversal is proven by this command. The new gate independently decompresses each page in Python and manually consumes every ID in order, compares with original notes and checks each block and archive digest, including a partial final page. It rejects nonstrict profiles and mismatched trusted source counts/digests. Report actual results only after CI passes. A leaderboard administrator still decides eligibility; provide the format specification, exact archive, trusted original record digest and audit output when requesting review.
