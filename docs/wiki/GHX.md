# Experimental GHX v0.15 import (fork only)

This fork integrates the pinned GHX reader (all block codecs 0–19, both
container revisions, plain and compressed manifests). It does not change
the upstream engine. Enable it explicitly in a desktop build:

```sh
sudo apt-get install cmake ninja-build zlib1g-dev libbz2-dev liblzma-dev libssl-dev rapidjson-dev
cmake -S . -B build/ghx -G Ninja -DGH_ENABLE_GHX=ON
cmake --build build/ghx
```

The existing zstd library is reused. On Windows, equivalent CMake-visible
ZLIB, BZip2, LibLZMA, OpenSSL and RapidJSON packages are required. The flag is
off by default so existing upstream builds (including Android, iOS and
legacy Windows) do not gain mandatory dependencies. These targets have not
yet been qualified for GHX. Put a .ghx beside the song's audio and normal
Psych metadata. The scanner recognises GHX and the common loadChartFile
path reads it directly with no expanded JSON file.

Each validated raw note becomes one StreamedNote, then one gameplay Note.
The GHX-only flag bypasses both loading-time and finalization-time merging;
non-GHX charts retain the existing stacking behavior. The game still sorts
notes chronologically for play, maps raw lanes according to Psych rules
and uses double timestamps/float sustains. This is not arbitrary-precision
gameplay; the original GHX remains exact. Short positive sustains are kept
instead of the regular Psych threshold. Only arrays with three fields and
an optional string, boolean or null type are accepted; other extras, lanes
outside the engine range, and unrepresentable finite gameplay values are
rejected rather than silently dropping notes. A maximum of 10 million
resident records applies. The reader processes individual compressed
blocks, but gameplay is not yet a paged out-of-core runtime. The imported
chart's full note vectors still reside in RAM. The temporal index is not
used for gameplay; all records are checked by hashes, framing and counts.
No external record-list approval is implied.

This is read-only GHX integration. The editor may use its existing output
formats; direct native GHX export, transactional editing, full-scale
gameplay and validation of graphical/mobile/legacy builds remain future work.
The original GHX compressor remains the authoring tool.

The dedicated Experimental GHX integration workflow also builds an opt-in Windows x64 game with static vcpkg dependencies and publishes an experimental artifact only after the integration tests pass. Ordinary inherited Build workflow artifacts do not enable GHX. The dedicated workflow does not publish a release or open a pull request.
