// God's Hand of Principality and Demise. Copyright (c) 2026 deatuamae67-crypto.
// All rights reserved; see LICENSE. Forking is not allowed: contribute through issues.

// Song library: the built-in songs plus any FNF-style songs found in the
// `songs/` and `mods/` folders next to the executable.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "audio.hpp"
#include "chart.hpp"
#include "composer.hpp"
#include "song_scan.hpp"
#ifdef GH_ENABLE_GHX
#include "ghx_paged.hpp"
#endif

namespace gh {

struct Prepared {
    bool ok = false;
    std::string error;
    Chart chart;
    std::string chartPath;  // the file the chart came from ("" for a built-in song or an AutoChart)
    PcmPtr inst, voiceP, voiceO;
#ifdef GH_ENABLE_GHX
    std::unique_ptr<GhxGameplaySource> paged;
#endif
    // Snapshot the bytes actually parsed, before an editor can change them.
    std::string eventsPath, eventsHash;
    bool ambiguousEvents = false;
};

class Library {
public:
    // progress: shown while .zip mods unpack (they can take a while).
    void scan(const std::string& baseDir, const std::function<void(const std::string&, double)>& progress = {});
    const std::vector<SongEntry>& songs() const { return songs_; }
    const SongEntry* find(const std::string& id) const;
    int customCount() const { return customCount_; }
    const std::string& report() const { return report_; }
    const std::string& installReport() const { return installReport_; }
    // Every folder of the enabled mods that holds assets (images/, characters/,
    // stages/, sounds/, music/, videos/, shaders/, fonts/), its own mod's
    // first: a song looks there for what its own folders do not have, since
    // mods reuse each other's assets.
    std::vector<std::string> sharedAssetRootsFor(const SongEntry& e) const { return sharedRootsFor(assets_, e); }
    // The editors: every mod's asset folders by mod (its folder in mods/), and all of them.
    const std::map<std::string, std::vector<std::string>>& packRoots() const { return assets_.packRoots; }
    const std::vector<std::string>& allAssetRoots() const { return assets_.sharedRoots; }

    // Heavy work (decoding, composing, parsing). Thread-safe.
    // extraKeys = false: every chart gets 4 keys (Options, Extra keys).
    // forceAutoChart: a chart made from the song's audio even when it has charts.
    // chartFile: this chart instead of the song's own (the chart editor's
    // preview: its notes and events as they are, so events.json is not read).
    Prepared prepare(const SongEntry& e, const std::string& diff, bool mirror, bool extraKeys = true, bool forceAutoChart = false,
                     const std::string& chartFile = std::string(), bool pagedGhx = false, const Chart* chart = nullptr);
    PcmPtr preview(const SongEntry& e);  // instrumental only, for menus
    // The song's audio read again from its files, the chart left alone (the
    // chart editor's Reload audio).
    Prepared reloadAudio(const SongEntry& e);

    // Menu music (composed once).
    PcmPtr menuMusic(double* loopSec);

private:
    struct BuiltinAudio {
        std::string id;
        std::shared_ptr<Composition> comp;
        PcmPtr inst, vp, vo;
    };
    BuiltinAudio builtinAudio(const SongDef& def);

    std::vector<SongEntry> songs_;
    SongScan assets_;  // the asset folders of the scan (its songs moved to songs_)
    int customCount_ = 0;
    std::string report_, installReport_;
    std::mutex mtx_;
    BuiltinAudio cache_;
    std::mutex customMtx_;
    std::string customCacheKey_, customInstKey_;
    PcmPtr customInst_, customVoices_, customVp_, customVo_;
    std::mutex menuMtx_;
    PcmPtr menu_;
    double menuLoop_ = 0;
};

}  // namespace gh
