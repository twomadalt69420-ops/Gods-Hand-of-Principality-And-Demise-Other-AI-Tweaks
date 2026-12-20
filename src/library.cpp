// God's Hand of Principality and Demise. Copyright (c) 2026 deatuamae67-crypto.
// All rights reserved; see LICENSE. Forking is not allowed: contribute through issues.

#include "library.hpp"

#include <algorithm>
#include <filesystem>
#include <map>
#include <set>
#include <system_error>

#include "autochart.hpp"
#include "chart_stream.hpp"
#include "ghx_chart.hpp"
#include "ghx_psych_policy.hpp"
#include "common.hpp"
#include "json.hpp"
#include "mod_install.hpp"
#include "sha256.hpp"

namespace gh {

namespace fs = std::filesystem;

static fs::path toPath(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

static std::string pathStr(const fs::path& p) {
    auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

static std::vector<fs::path> listDir(const fs::path& dir, bool wantDirs) {
    std::vector<fs::path> out;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return out;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        const bool isDir = it->is_directory(e2);
        if (isDir == wantDirs) out.push_back(it->path());
    }
    std::sort(out.begin(), out.end());
    return out;
}

void Library::scan(const std::string& baseDir, const std::function<void(const std::string&, double)>& progress) {
    songs_.clear();
    assets_ = SongScan();
    for (const SongDef& def : builtinSongs()) {
        SongEntry e;
        e.id = "builtin:" + def.id;
        e.title = def.title;
        e.subtitle = def.blurb;
        e.builtin = true;
        e.def = &def;
        e.diffs = def.diffs;
        e.color = def.color;
        e.opponent = def.opponent;
        songs_.push_back(e);
    }
    const size_t firstCustom = songs_.size();
    const fs::path base = toPath(baseDir);
    installReport_.clear();
    installModZips(pathStr(base / "mods"), installReport_, progress);

    scanSongsDir(pathStr(base / "songs"), assets_);
    scanModsDir(pathStr(base / "mods"), assets_);
    for (SongEntry& e : assets_.songs) songs_.push_back(std::move(e));
    assets_.songs.clear();
    std::sort(songs_.begin() + std::ptrdiff_t(firstCustom), songs_.end(),
              [](const SongEntry& a, const SongEntry& b) { return toLower(a.title) < toLower(b.title); });
    customCount_ = int(songs_.size() - firstCustom);
    report_ = std::to_string(customCount_) + " custom song" + (customCount_ == 1 ? "" : "s") + " found";
}

const SongEntry* Library::find(const std::string& id) const {
    for (const SongEntry& e : songs_)
        if (e.id == id) return &e;
    return nullptr;
}

Library::BuiltinAudio Library::builtinAudio(const SongDef& def) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (cache_.id == def.id && cache_.comp) return cache_;
    BuiltinAudio a;
    a.id = def.id;
    a.comp = compose(def, true);
    auto inst = std::make_shared<Pcm>();
    inst->channels = 2;
    inst->data = std::move(a.comp->inst);
    auto vp = std::make_shared<Pcm>();
    vp->channels = 1;
    vp->data = std::move(a.comp->voiceP);
    auto vo = std::make_shared<Pcm>();
    vo->channels = 1;
    vo->data = std::move(a.comp->voiceO);
    a.inst = inst;
    a.vp = vp;
    a.vo = vo;
    cache_ = a;
    return a;
}

// The whole track decoded (AutoChart reads all of it).
static PcmPtr loadOrNull(const std::string& path) {
    if (path.empty()) return nullptr;
    auto p = std::make_shared<Pcm>();
    std::string err;
    if (!loadAudioFile(path, *p, err)) return nullptr;
    return p;
}

// A song's track: playable at once, decoded while it plays.
static PcmPtr streamOrNull(const std::string& path, double startFraction = 0.0) {
    return loadSongAudio(path, startFraction);
}

Prepared Library::prepare(const SongEntry& e, const std::string& diff, bool mirror, bool extraKeys, bool forceAutoChart,
                          const std::string& chartFile, bool pagedGhx, const Chart* chart) {
    Prepared p;
    // A chart given instead of the song's own (the chart editor's preview,
    // AutoChart's and SNIFF's PLAY CHART): it is played over the song's
    // audio, whatever made the song's chart.
    const bool given = chart || !chartFile.empty();
    auto override = [&]() {
        if (chart) {
            p.chart = *chart;
            if (!extraKeys && p.chart.keys != 4) {
                // Extra keys off: 4 keys, as a JSON chart gets (lane = value % 4).
                for (Note& n : p.chart.notes) n.lane = uint16_t(n.lane % 4);
                p.chart.keys = 4;
                p.chart.sideKeys[0] = p.chart.sideKeys[1] = 0;
                p.chart.finalize(p.chart.tempo.empty() ? 120 : p.chart.tempo.front().bpm);
            }
        } else {
            std::string err;
            if (!loadChartFile(chartFile, diff, p.chart, err, {}, 0, extraKeys)) {
                p.error = err;
                return false;
            }
            p.chartPath = chartFile;
        }
        if (p.chart.title.empty()) p.chart.title = e.title;
        p.chart.difficulty = diff;
        return true;
    };
    if (e.builtin && e.def && !forceAutoChart) {
        BuiltinAudio a = builtinAudio(*e.def);
        if (given) {
            if (!override()) return p;
        } else {
            buildChart(*e.def, *a.comp, diff, p.chart);
        }
        p.inst = a.inst;
        p.voiceP = a.vp;
        p.voiceO = a.vo;
    } else if (e.autoChart || forceAutoChart) {
        int d = 1;
        if (forceAutoChart) d = diff == "Easy" ? 0 : diff == "Hard" ? 2 : 1;
        else
            for (size_t i = 0; i < e.diffs.size(); ++i)
                if (e.diffs[i] == diff) d = int(i);
        if (e.builtin && e.def) {  // the built-in songs' own audio, charted anew
            BuiltinAudio a = builtinAudio(*e.def);
            p.inst = a.inst;
            p.voiceP = a.vp;
            p.voiceO = a.vo;
        } else {
            std::lock_guard<std::mutex> lk(customMtx_);
            // A streamed copy (the menu's preview) does not hold all the samples.
            if (customInstKey_ != e.id || !customInst_ || customInst_->stream) {
                customInstKey_ = e.id;
                customInst_ = loadOrNull(e.inst);
            }
            customCacheKey_.clear();
            p.inst = customInst_;
            // A charted song's voices play along with the AutoChart.
            if (forceAutoChart && !e.autoChart) {
                if (!e.voices.empty()) p.voiceP = streamOrNull(e.voices);
                else {
                    p.voiceP = streamOrNull(e.voicesP);
                    p.voiceO = streamOrNull(e.voicesO);
                }
            }
        }
        if (!p.inst) { p.error = "cannot decode " + e.inst; return p; }
        // A difficulty AutoChart saved (.ghx): read, not made again.
        std::string saved;
        for (size_t i = 0; i < e.diffs.size() && i < e.chartPaths.size(); ++i)
            if (e.diffs[i] == diff && !e.chartPaths[i].empty() && !forceAutoChart) saved = e.chartPaths[i];
        if (given) {
            if (!override()) return p;
        } else if (!saved.empty()) {
            std::string err;
            p.chartPath = saved;
            if (!loadChartFile(saved, diff, p.chart, err, {}, 0, extraKeys)) {
                p.error = err;
                return p;
            }
            if (p.chart.title.empty()) p.chart.title = e.title;
            p.chart.difficulty = diff;
        } else {
            if (!kAutoChartOpen) {  // issue #114: nothing is charted by AutoChart for now
                p.error = "This song has no chart, and AutoChart is closed for now: chart it in the chart editor or SNIFF";
                return p;
            }
            AutoChartInfo info;
            const auto model = autoChartModel();  // trained on the mods' charts, when Options allow it
            if (!autoChart(p.inst->data.data(), p.inst->frames(), p.inst->channels, Mixer::kRate, d, p.chart, &info, model.get())) {
                p.error = "AutoChart found no rhythm in this audio";
                return p;
            }
            p.chart.title = e.title;
            p.chart.difficulty = diff;
            p.chart.autoCharted = true;  // the shame watermark (issue #36)
        }
    } else {
        size_t idx = 0;
        for (size_t i = 0; i < e.diffs.size(); ++i)
            if (e.diffs[i] == diff) idx = i;
        if (idx >= e.chartPaths.size() && !given) { p.error = "no chart for difficulty " + diff; return p; }
        if (given) {
            if (!override()) return p;
        } else {
            std::string meta;
            if (!e.metaPath.empty()) readTextFile(e.metaPath, meta);
            std::string err;
            p.chartPath = e.chartPaths[idx];
#ifdef GH_ENABLE_GHX
            if (pagedGhx && hasGhxExtension(p.chartPath)) {
                try {
                    if (mirror) throw std::runtime_error("Paged GHX: mirror is not supported");
                    p.paged=std::make_unique<GhxGameplaySource>(p.chartPath,diff,extraKeys,ghxDesktopAdmission());
                    if (!p.paged->chronological()) throw std::runtime_error("Paged GHX requires globally time-ordered records");
                    p.chart=p.paged->metadata();
                    ghxMinScrollMultiplier(p.chart);
                } catch(const std::exception& ex) {p.error=ex.what();p.paged.reset();return p;}
            } else
#endif
            if (!loadChartFile(p.chartPath, diff, p.chart, err, meta, 0, extraKeys)) {
                p.error = err;
                return p;
            }
            if (p.chart.title.empty()) p.chart.title = e.title;
            p.chart.difficulty = diff;
        }
        // Psych keeps events in a separate events.json next to the charts.
        for (const fs::path& f : given ? std::vector<fs::path>{} : listDir(toPath(e.dataDir), false)) {
            if (!equalsI(pathStr(f.filename()), "events.json")) continue;
            if (!p.eventsPath.empty()) p.ambiguousEvents = true;
            p.eventsPath = pathStr(f);
            p.eventsHash.clear();
            std::string evText;
            if (readTextFile(p.eventsPath, evText)) {
                Sha256 hash;
                hash.update(evText.data(), evText.size());
                p.eventsHash = hash.finishHex();
#ifdef GH_ENABLE_GHX
                if(p.paged) {
                    json::Document events;
                    if(!events.parse(evText)) {p.error="Paged GHX: malformed external events.json";p.paged.reset();return p;}
                }
#endif
                psych::parseEvents(evText, p.chart.events);
                std::stable_sort(p.chart.events.begin(), p.chart.events.end(),
                                 [](const psych::ChartEvent& a, const psych::ChartEvent& b) { return a.timeMs < b.timeMs; });
            }
        }
        {
            std::lock_guard<std::mutex> lk(customMtx_);
            if (customCacheKey_ != e.id) {
                customCacheKey_ = e.id;
                if (customInstKey_ != e.id) customInst_ = streamOrNull(e.inst);
                customInstKey_ = e.id;
                customVoices_ = streamOrNull(e.voices);
                customVp_ = streamOrNull(e.voicesP);
                customVo_ = streamOrNull(e.voicesO);
            }
            p.inst = customInst_;
            if (customVp_ || customVo_) {
                p.voiceP = customVp_;
                p.voiceO = customVo_;
            } else {
                p.voiceP = customVoices_;  // one shared vocal track: muted on any miss
            }
        }
    }
    if (mirror) {
        p.chart.mirror();
        if (p.voiceO) std::swap(p.voiceP, p.voiceO);
    }
#ifdef GH_ENABLE_GHX
    if (p.paged) {
        try {ghxMinScrollMultiplier(p.chart);}
        catch(const std::exception& ex){p.error=ex.what();p.paged.reset();return p;}
        if (!p.paged->count()) {p.error="chart has no notes";return p;}
        if (!p.inst && !p.voiceP && !p.voiceO) {p.error="Paged GHX requires playable audio";return p;}
    } else
#endif
    if (p.chart.notes.empty()) { p.error = "chart has no notes"; return p; }
    p.ok = true;
    return p;
}

Prepared Library::reloadAudio(const SongEntry& e) {
    Prepared p;
    if (e.builtin && e.def) {
        const auto a = builtinAudio(*e.def);
        p.inst = a.inst;
        p.voiceP = a.vp;
        p.voiceO = a.vo;
    } else {
        std::lock_guard<std::mutex> lk(customMtx_);
        customInstKey_ = customCacheKey_ = e.id;
        customInst_ = streamOrNull(e.inst);
        customVoices_ = streamOrNull(e.voices);
        customVp_ = streamOrNull(e.voicesP);
        customVo_ = streamOrNull(e.voicesO);
        p.inst = customInst_;
        if (customVp_ || customVo_) {
            p.voiceP = customVp_;
            p.voiceO = customVo_;
        } else {
            p.voiceP = customVoices_;
        }
    }
    p.ok = p.inst != nullptr;
    if (!p.ok) p.error = "cannot decode " + e.inst;
    return p;
}

PcmPtr Library::preview(const SongEntry& e) {
    if (e.builtin && e.def) return builtinAudio(*e.def).inst;
    std::lock_guard<std::mutex> lk(customMtx_);
    if (customInstKey_ != e.id) {
        // Only the instrumental is needed for a preview; prepare() loads voices.
        // The menu plays it from 30% in: decoded from there first.
        customInstKey_ = e.id;
        customCacheKey_.clear();
        customInst_ = streamOrNull(e.inst, 0.3);
    }
    return customInst_;
}

PcmPtr Library::menuMusic(double* loopSec) {
    std::lock_guard<std::mutex> lk(menuMtx_);
    if (!menu_) {
        auto comp = compose(menuTheme(), true);
        auto p = std::make_shared<Pcm>();
        p->channels = 2;
        p->data = std::move(comp->inst);
        menu_ = p;
        menuLoop_ = comp->loopSec;
    }
    if (loopSec) *loopSec = menuLoop_;
    return menu_;
}

}  // namespace gh
