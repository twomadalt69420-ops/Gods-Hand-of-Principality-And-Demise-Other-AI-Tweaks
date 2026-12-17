# Consolidated integration: upstream 2.8.0 and strict GHX

PR #6 consolidates the changes from #3, #4 and #5. The comparison below describes the selected resolutions.

## Immutable inputs

- Fork baseline: 00d885a55d9558d64ae3aaadc3593bbe249a110c
- PR #3 (strict GHX, desktop portability, GHXO v6): 412d034b356201b6909b56c8423b413af40cfcc0
- PR #4 (original God's Hand upstream 2.8.0): dc109b5f999dc3353d086c4db71682d5464bc9c0
- PR #5 (upstream port, strict adapters and tests): 2408f9e510b114250c4846443003cdfad564c19d

The integration keeps both source branches. PR #5 is already an ancestor. The reconciliation commit includes the exact inputs of #3 and #4 as additional parents. The current tree starts from PR #5, imports the 16 non-overlapping PR #3 paths, and combines CMake changes. Encoder portability fix already matches.

## Reconciled PR #3 changes

The following entries record the resolution of the ten overlaps between PRs #3 and #5.

- [x] `src/count_charts.cpp` (direct JSON uses equivalent upstream-compatible verified writer and progress adapter; transformed explicit inputs refused; unit-only legacy projection retained without fallback) (PR3 blob `c2741b836beff4bc064040daf0c378418f09d516`, PR5 blob `4128e3a57685e7b1b3166c6d590ed354ea840924`)
- [x] `src/discord_rpc.cpp` (explicit connection reset restored; upstream explanatory comments retained) (PR3 blob `a1f952819f8ea1bcf580b5756aa75ea5d3bb4bdd`, PR5 blob `f00114bbf0fef7589184235b7ff2b427f617d441`)
- [x] `src/discord_rpc.hpp` (equivalent declaration and comment) (PR3 blob `401da68d5e6fdb2231c7e844c432974f77cc8e7a`, PR5 blob `433417a367bb6f27c6e3768404a02601ffa83ac9`)
- [x] `src/sha256.cpp` (zero-length guards restored from PR #3; retained upstream header) (PR3 blob `4657c9faf3a96f39aca31a2c95a98d9429a0edce`, PR5 blob `18f9cd0c9459614c6fdb0efca976f991c080600e`)
- [x] `src/sha256.hpp` (only the upstream copyright header differs) (PR3 blob `bb090cfe88445e358da19aad0d8c17bf123a386b`, PR5 blob `500a29ec30fe5df0e972160997e32b5bfc0f4f72`)
- [x] `src/state_editors.cpp` (strict JSON source selection, fresh destination, conditional GHX target) (PR3 blob `8c2edc14e725275637d1901b81a6accaa835f5ee`, PR5 blob `8708c20555d8524eacd278971eee0c592434f097`)
- [x] `src/state_sniff.cpp` (transactional separate GHX copy with unit-record and size checks, no rename on GHX export; legacy outputs retained) (PR3 blob `73c41c76b5679ce9379f404becbfeaaf49780c75`, PR5 blob `7bcd810238d645ef812e62b416f6a4eb5c14a822`)
- [x] `tests/tests.cpp` (PR #3 connected-state assertions already present) (PR3 blob `c977372bb1b33da2dd95d785d2b3a46a6ee42cfe`, PR5 blob `2b69552a538fea73315e63551cdf79ce989db91f`)
- [x] `tests/update_tests.cpp` (portable versus dispatch boundary tests restored) (PR3 blob `e2def2de17454796f16b2d0de7fb0f3497001218`, PR5 blob `0eb5d13375bc7e410b1bca7fa0f0572037a54381`)
- [x] `third_party/ghx/src/reader.cpp` (PR #5 differs from the baseline only by the macOS type fix; PR #3 includes it. Numeric fast path now bounded; larger values use the existing parser) (PR3 blob `35aaab7a71a8862845c44dfe4f7c742fe5302a43`, PR5 blob `5e8a3134301f8b0070a655cf453f01f32bd4684f`)

## Outstanding work inherited from PR #5 / #4

- [x] Inventory the divergent paths against original 2.8.0 and compare the PR #3 changes with the resulting tree. See the table below.
- [x] Preserve the portable and full reader paths, individual scoring and separate legacy sources.
- [x] Share the strict export transaction across the ordinary editor, SNIFF and converter. Validate progress, cancellation, space and no-overwrite behavior.
- [x] Scanner and engine tests passed on `7cd75ad` (14/14 applicable CI jobs). Subsequent source changes require revalidation.
- [x] Linux and Windows GHX builds, including ARM64, and the GHXO v6 cross-reader passed on `9222991f`. Repeat on the final revision. Apple validation remains manual.
- [x] Add full-build GHXS v10 playback and read-only input in the editor.
- [ ] Direct unit-record THR/FNC1 import is tracked separately.
- [x] Retain the three input histories, including upstream 2.8.0.
- [ ] Recheck CI before integrating these changes. Original 2.8.0 is a read-only test reference.

## Temporary Apple CI policy (2026-12-16)

At the fork maintainer's request, automatic CI no longer schedules macOS Intel/ARM64 or iOS jobs. The existing Apple build, simulator and native GHX tests are preserved and can be requested with the `apple` boolean in manual workflow dispatch. Linux, Windows (including legacy build targets) and Android remain in their normal CI paths. Apple platforms are not certified by a non-Apple green run; no source compatibility code has been removed. Re-enable the default matrices when Apple runners are reliable again.

## Reconciliation after the first green CI

Revision `7cd75ad` passed 14 applicable checks. Apple/iOS and publication were intentionally skipped. Restored PR #3 zero-length SHA-256 guards, boundary tests, and explicit Discord stop state; six overlap paths are reconciled. Three PR #3 overlap paths remain (count_charts, state_editors, state_sniff), along with the outstanding upstream reconciliation. No main merge yet.

## Export reconciliation

The three remaining PR #3 overlap paths are reconciled. The strict converter uses the existing progress-aware verified JSON writer, refuses implicit transformations of explicit sources and reports unit-only projected exports accurately. The converter UI selects physical JSON for GHX and refuses existing destinations. SNIFF uses separate transactional GHX copies with no grouped occurrences or backup renames on that path. Existing legacy GHC/JSON outputs are preserved. All 10 PR #3 overlap paths are now addressed; upstream-only reconciliation and CI remain pending. No claim of byte-exact raw legacy import or native GHXS v10 gameplay.

## Editor and CI follow-up

Integrated 111 upstream editor diff hunks for beat-relative clipboard, section copy/paste, Psych grid and touch selection, rendering density/label placement, in-memory preview, and editor presentation. Preserved all four fork-specific editor changes and the strict separate GHX export, existing legacy save options and provenance policy. Upstream grouped-note save/automatic fallback and its associated async UI are intentionally not imported; remaining compatible save features require review. The GHX integration workflow now runs for every test-source change, including scanner and update regressions. Revision `955265e` passed nine general checks; the prior GHX integration run failed on transformed-title test expectations which `955265e` addressed, but GHX-enabled rerun was missing. New CI pending.

## Reading ordinary 2.8.0 GHX files

Reconciled the production block dispatcher with upstream. Codecs 35 and
40 now reach the same reader as the existing paged game and editor.
The fork keeps its explicit occurrence rules and additional encoder
experiments. There is no grouped-score import or automatic migration.
The native v6 workflow also checks the fixed GHX reference at `a16892bb`
against the ordinary editor and botplay. This is separate from loading
GHXO or GHXS in the game. Keep those items open until tested end to end.

## Export progress and cancellation

The converter, SNIFF and ordinary chart editor now share the same verified
export. The converter reads original JSON tokens directly. The ordinary editor
and SNIFF export their current unit-note representation and retain their
one-million-note UI limit. The editor snapshots JSON on the UI thread and
SNIFF copies its chart before starting the worker. Large inputs should use
the streaming converter. The dedicated paged GHX editor retains its existing
save controls and edit journal.

During export, Escape requests cancellation. The worker polls during source
hashing, every 1,024 records of writing and verification, at phase boundaries,
and before creating a hard link to the new destination. A codec call already
in progress can delay cancellation. After the final link succeeds the output
is committed. Free space is checked before staging, at phase boundaries and
every 65,536 packed or verified records. The default 1 MiB reserve is a
minimum free-space check. It cannot guarantee that the entire output will fit.

The editor tests interrupt both passes at record 1,024 of 2,049, stop before
publication, and exercise an insufficient reserve, a cancelled generator and
an exact successful export. The engine tests also interrupt SNIFF staging and
check source preservation and the absence of a published file on failure.

## Follow-up against upstream dc109b5

The 2.8.0 input has 191 paths changed from the common tree, including
five deleted legacy assets. The fork uses the upstream codec dispatcher
and keeps its longer-lived addressed reader, paged gameplay, verified
writer and explicit-note policy. The bundled shims match upstream. The
full desktop writer still links the external codec libraries. Default
builds without GHX do not provide this writer.

- Check native file positions and read extents before narrowing. A boundary
  test checks the largest representable read and the first rejected byte
  count without trying to allocate a huge buffer.
- Use the Mods menu parser for both load order and switches. The first
  case-insensitive occurrence controls both. Keep legacy charts intact
  and use the upstream availability flag for songs with no authored chart.
- Restore `--editor-save` for the regular editor. The paged GHX editor
  writes a fresh edited copy. An explicit `--editor-export` destination
  takes precedence. A GHX destination in the ordinary editor now goes
  through the same unit-note worker as the graphical export button.
- Run the graphical editor twice against a new three-note fixture. Verify
  that the native reader opens the first output and that the second attempt
  refuses the existing path without changing its SHA-256 digest.

## Read-only GHX in ordinary builds

The default build links the resident reader with the upstream compatibility
headers, miniz, zstd and engine digest code. It reads supported ordinary
files with up to 10 million records. The scanner excludes charts that
require paging. The portable editor refuses editing individual-note charts
to avoid losing duplicates. Full builds keep their original native libraries,
paging, writer, and export controls. Both options can also be disabled.

The core workflow exercises Unicode, decimal and codec checks and plays
plain and indexed fixtures with duplicate notes. It also checks refusal of
unsupported or damaged inputs and writing in the portable build. Native
GHXS restoration is available in full builds. Direct THR/FNC1 imports are separate.

## Comparison with original 2.8.0 after the portable reader

Across the 191 paths changed upstream from `89fb122d` to `dc109b5f`,
149 match the resulting file or deletion. The following 42 differ. The
comparison covers path and blob identity, added and removed lines, and
targeted tests. A different blob can include a deliberate fork feature,
a different implementation or a remaining gap.

| Paths | Count | Result in the fork |
| --- | ---: | --- |
| Build workflow, CMake, README | 3 | Portable reader by default, full build on request, manual Apple runs and fork-specific export instructions. |
| App, common, Discord and SHA-256 | 5 | Preserve fork state, activity shutdown and zero-length hashing guards. |
| Chart, stream, library, Psych, session and play state | 11 | Preserve physical occurrences and paged playback. The grouped chart cache is bypassed for GHX. Check the AutoChart marker in both loaders. |
| Count charts, JSON merging, scanning, SNIFF and editor screens | 8 | Keep legacy counts separate. No silent GHX migration or fallback to counted formats. Use cancelable export to fresh destinations. |
| GHX chart adapter and header | 2 | Keep the strict reader/writer adapter. Upstream's grouped gameplay for listed charts is outside this path. |
| Scanner, update, core and GHX tests | 4 | Test fork export and discovery semantics separately. Upstream count expansion and cache tests do not establish individual occurrence identity. |
| Vendored GHX sources, headers and provenance | 9 | Retain extra encoders in the full build, bounded numeric parsing and the portable decoder. Do not rely on a trusted directory shortcut. |

The comparison with PR #3 covers 28 changed paths. Seven still match
exactly. The other 21 include changes to the async exporter, tests, reader,
workflow matrices, documentation and newer codec support. No ancestry
claim follows from the path counts. The earlier branches remain intact.

### AutoChart compatibility

A marked resident `.ghx` next to loose audio can provide a saved
difficulty. A matching filename alone is insufficient. Prefer an existing
GHAC with the same stem, avoid writing on scan, and omit files that need
a paged loader from the loose-audio list. Preserve the AutoChart marker
in the paged session as well as in resident playback. Refuse conversion
of a marked chart through paths that would lose its origin.

### Outstanding differences

The cross-reader job builds an isolated, unmodified 2.8.0 core with a
test driver. It lowers only the listed-writer threshold, then writes
131,073 physical notes across several revision-3 blocks using codec 35.
The fork must match the JSON arrays and play each tap separately. A short
admission budget and a damaged second block must fail. This exercises the
listed path without making a billion-note capacity claim. Keep the upstream grouped-score cache
and implicit count conversion out of this check. Direct raw THR/FNC1
import and native GHXS restoration require their own conformance cases.

## GHXS v10 admission

The transport, envelope and dictionary inverse come from GHX commit
`63b9319ec52f5b9206cf0fe6eaacf124cb5ae6cb`. The fork shares its existing
GHE4/5/6 decoder with the ordinal test. A prepared source owns the cache
until all page readers and workers have finished. The input stays
read-only and the editor still checks the original file hash on export.
Full builds accept `.ghxs` case-insensitively. A same-stem ordinary
`.ghx` retains priority. The portable reader does not claim GHXS support.

The cross-reader job compares twelve transports against the same source
and ordinary GHX event digest. It checks every tap, export and temporary
directory cleanup. A wrong body checksum and input, output or occurrence
limits must prevent playback. The working archive is revision 1 and uses
the ordinary temporal reader. The strict input remains the evidence.
