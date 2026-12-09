// God's Hand of Principality and Demise. Copyright (c) 2026 deatuamae67-crypto.
// All rights reserved; see LICENSE. Forking is not allowed: contribute through issues.

#include "app.hpp"
#include "i18n.hpp"
#include "app_icon.hpp"
#include "check_scripts.hpp"
#include "autochart_train.hpp"
#include "count_charts.hpp"
#include "flp_count.hpp"
#include "json_merge.hpp"
#include "performance.hpp"
#include "scene_draw.hpp"
#include "psych_ui.hpp"

#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <thread>
#include <typeinfo>

#include "chart_stream.hpp"
#include "common.hpp"
#include "gfx.hpp"
#include "platform.hpp"
#include "psych_menus.hpp"
#include "pulseforge_ui.hpp"
#include "forge_music.hpp"
#include "process.hpp"
#include "sysinfo.hpp"
#include "raylib.h"

// The audio buffer raylib opens the device with (CMakeLists.txt adds them
// to raylib's raudio.c; 0: miniaudio's default).
extern "C" {
extern unsigned int GhAudioPeriodMs, GhAudioPeriods;
}

#ifndef GH_VERSION
#define GH_VERSION "dev"  // set by CMake from project(VERSION)
#endif

namespace gh {

static App* g_app = nullptr;
App& app() { return *g_app; }

int App::start(int argc, char** argv) {
    delete g_app;
    g_app = new App();
    return g_app->run(argc, argv);
}

// Android log: which screen is open (the emulator test follows the game by it).
static void logScreen(const State& s) { platform::log(std::string("screen ") + typeid(s).name()); }

static std::vector<std::string> splitCommas(const std::string& s) {
    std::vector<std::string> v;
    size_t p = 0;
    for (;;) {
        const size_t e = s.find(',', p);
        v.push_back(s.substr(p, e == std::string::npos ? std::string::npos : e - p));
        if (e == std::string::npos) break;
        p = e + 1;
    }
    return v;
}

static std::vector<double> parseList(const char* s) {
    std::vector<double> v;
    std::string cur;
    for (const char* p = s;; ++p) {
        if (*p == ',' || *p == 0) {
            if (!cur.empty()) v.push_back(std::atof(cur.c_str()));
            cur.clear();
            if (*p == 0) break;
        } else {
            cur += *p;
        }
    }
    return v;
}

void App::change(std::unique_ptr<State> next) {
    if (next_) return;  // a transition is already running
    next_ = std::move(next);
    fadeDir_ = 1;
}

void App::startMenuMusic() {
    if (menuMusic_ || !menuPcm_) return;
    mixer.setTracks(menuPcm_, nullptr, nullptr);
    mixer.setRate(1.0);
    if (forgeMusic_) mixer.setLoop(false);  // a playlist: the next track when this one ends
    else mixer.setLoop(true, 0, menuLoop_);
    mixer.play(0);
    menuMusic_ = true;
}

void App::stopMenuMusic() {
    if (!menuMusic_) return;
    mixer.stop();
    mixer.clear();
    menuMusic_ = false;
}

double App::menuBeat() {
    if (menuMusic_) return mixer.time(now) * menuBpm_ / 60.0;
    return (now - startTime) * menuBpm_ / 60.0;
}

void App::applyLanguage() { i18n::setLanguage(settings.language, sysinfo::deviceLanguage(), base + "assets/"); }

void App::applyVolumes() {
    platform::rememberVolume(effectiveVolume());
    if (!platform::inBackground()) SetMasterVolume(effectiveVolume());
    mixer.setVolume(settings.musicVol);
    sfxSetVolume(settings.sfxVol);
}

void App::saveSettings() { settings.save(userDir + "settings.cfg"); }

// The first time the per-user folder is used, what the game's folder has
// (settings, scores, saves, replays) is copied over; nothing is deleted.
static void moveInUserData(const std::string& from, const std::string& to) {
    namespace fs = std::filesystem;
    auto p = [](const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); };
    std::error_code ec;
    for (const char* f : {"settings.cfg", "scores.cfg"})
        if (!fs::exists(p(to + f), ec) && fs::exists(p(from + f), ec)) fs::copy_file(p(from + f), p(to + f), ec);
    for (const char* d : {"saves", "replays"})
        if (!fs::exists(p(to + d), ec) && fs::is_directory(p(from + d), ec))
            fs::copy(p(from + d), p(to + d), fs::copy_options::recursive | fs::copy_options::skip_existing, ec);
}

void App::volumeKeys() {
    if (platform::kMobile) return;  // phones have their own volume buttons
    auto hit = [&](std::initializer_list<int> keys) {
        for (int k : keys)
            if (input.pressed(k) && !state_->keyReserved(k)) return true;
        return false;
    };
    int step = 0;
    bool mute = false;
    if (hit({KEY_EQUAL, KEY_KP_ADD})) step = 1;
    else if (hit({KEY_MINUS, KEY_KP_SUBTRACT})) step = -1;
    else if (hit({KEY_ZERO, KEY_KP_0})) mute = true;
    if (!step && !mute) return;
    if (mute) {
        settings.muted = !settings.muted;
    } else {
        settings.muted = false;
        settings.masterVol = clampv(float(std::round(settings.masterVol * 10.0f + float(step)) / 10.0f), 0.0f, 1.0f);
    }
    applyVolumes();
    saveSettings();
    volumeShownAt_ = now;
    if (!settings.muted) sfxPlay(Sfx::Scroll);
}

// Flixel's sound tray: ten bars at the top of the screen for a moment.
void App::drawVolumeTray() {
    const double t = now - volumeShownAt_;
    if (t < 0 || t > 1.8) return;
    const float slide = t < 1.5 ? 0.0f : float((t - 1.5) / 0.3);  // slides back up
    const float w = 200, h = 64, x = gfx::W / 2 - w / 2, y = 6 - slide * (h + 10);
    DrawRectangleRounded({x, y, w, h}, 0.2f, 6, Color{0, 0, 0, 200});
    const int level = settings.muted ? 0 : int(std::lround(settings.masterVol * 10));
    for (int i = 0; i < 10; ++i) {
        const float bh = 6 + i * 2.6f, bx = x + 22 + i * 16.5f, by = y + 38 - bh;
        DrawRectangleRec({bx, by, 12, bh}, i < level ? WHITE : Color{255, 255, 255, 60});
    }
    gfx::text(gfx::FontId::Ui, settings.muted ? "MUTED" : TextFormat(i18n::trf("VOLUME %d%%"), level * 10), gfx::W / 2, y + 42, 18,
              WHITE, gfx::Align::Center, 1.0f);
}

void App::psychUiForSong(const std::vector<std::string>& modRoots) {
    PsychUi& ui = psychUi();
    if (!ui.active() || psychFolderInUse.empty()) return;
    std::string rep;
    if (ui.load(psychFolderInUse, rep, modRoots) > 0) ui.setActive(true);
    ui.applySounds();
}

void App::applyNotePalette() {
    if (settings.noteColorsOn) {
        psychUi().setPalette(settings.noteColors);
    } else {
        const Settings psych;
        psychUi().setPalette(psych.noteColors);
    }
}

void App::applyPsychUi() {
    PsychUi& ui = psychUi();
    ui.unload();
    ui.setNoteSkin(settings.noteSkin);       // Psych's Note Skins option
    ui.setSkinRoots(library.allAssetRoots());  // skins of every installed mod too
    applyNotePalette();                      // and its Note Colors
    ui.setSmooth(settings.antialiasing);
    psychReport.clear();
    psychFolderInUse.clear();
    if (settings.psychUi) {
        // No folder chosen (or it is gone): the most complete Psych Engine /
        // JS Engine copy already on disk, such as an engine installed as a mod pack.
        std::string folder = settings.psychFolder;
        psychAutomatic = folder.empty() || !DirectoryExists(folder.c_str());
        if (psychAutomatic) {
            const std::vector<PsychFolder> found = findPsychFolders(base);
            folder = found.empty() ? std::string() : found.front().path;
            platform::log(found.empty() ? std::string("no Psych Engine copy found")
                                        : "Psych Engine interface from " + folder + " (" + std::to_string(found.size()) + " copies found)");
        }
        psychFolderInUse = folder;
        if (folder.empty()) psychReport = "no Psych Engine or JS Engine copy found among your mods";
        else if (ui.load(folder, psychReport) > 0) ui.setActive(true);
        else psychReport = "nothing of the Psych Engine interface found there";
    }
    ui.applySounds();
    chooseMenuMusic();
}

void App::findForgeMusic() {
    // The player's folder (the app's own on phones) holds tracks copied there and fetched ones.
    forgeTracks = findPulseForgeTracks(settings.pulseForgeFolder, base, platform::userDir(), &forgeFolder);
    const auto now = std::find(forgeTracks.begin(), forgeTracks.end(), forgeNow_);
    forgeLast_ = now == forgeTracks.end() ? ~size_t(0) : size_t(now - forgeTracks.begin());
    platform::log(forgeTracks.empty() ? std::string("no PulseForge menu music found")
                                      : "PulseForge menu music: " + std::to_string(forgeTracks.size()) + " tracks in " + forgeFolder);
}

bool App::nextForgeTrack() {
    // A track that will not open is left out; the others still play.
    while (!forgeTracks.empty()) {
        size_t k = size_t(GetRandomValue(0, int(forgeTracks.size()) - 1));
        if (forgeTracks.size() > 1 && k == forgeLast_) k = (k + 1) % forgeTracks.size();
        PcmPtr pcm = loadSongAudio(forgeTracks[k]);  // streamed: it plays at once
        if (pcm && pcm->frames() > 0) {
            forgeLast_ = k;
            forgeNow_ = forgeTracks[k];
            menuPcm_ = pcm;
            menuLoop_ = double(pcm->frames()) / Mixer::kRate;
            menuBpm_ = 120;
            return true;
        }
        platform::log("PulseForge menu music: cannot play " + forgeTracks[k]);
        forgeTracks.erase(forgeTracks.begin() + long(k));
        forgeLast_ = ~size_t(0);
    }
    return false;
}

void App::chooseMenuMusic() {
    PsychUi& ui = psychUi();
    // No copy has PulseForge's music: it comes from PulseForge's repository
    // (issue #64), and plays from its first track in (run()).
    // Turned off (Options > Download PulseForge music): it stops after its file.
    if (!settings.pulseForgeDownload) forgeFetch.cancel();
    if (pf::on() && forgeTracks.empty() && settings.pulseForgeDownload && (!forgeFetch.started() || forgeFetch.cancelled()) &&
        !forgeFetch.busy() && !autoRun.enabled && !platform::userDir().empty()) {
        platform::log("PulseForge menu music: fetching it from PulseForge's GitHub repository");
        forgeFetchSeen_ = 0;
        forgeFetchDone_ = false;
        forgeFetch.start(base, platform::userDir() + "pulseforge/assets/menu/");
    }
    // Menu music: PulseForge's tracks in its style (when a copy has them),
    // Psych's freakyMenu while that interface is on, ours otherwise.
    const bool wantForge = pf::on() && !forgeTracks.empty();
    const bool wantPsych = !wantForge && ui.active() && !ui.menuMusic().empty();
    if (wantForge == forgeMusic_ && wantPsych == psychMenuMusic_ && (menuPcm_ || menuJob_.valid())) return;
    stopMenuMusic();
    if (menuJob_.valid()) menuJob_.wait();
    menuJob_ = {};
    menuPcm_.reset();
    psychMenuMusic_ = false;
    forgeMusic_ = false;
    if (wantForge && nextForgeTrack()) {
        forgeMusic_ = true;
        return;
    }
    if (wantPsych) {
        auto pcm = std::make_shared<Pcm>();
        std::string err;
        if (loadAudioFile(ui.menuMusic(), *pcm, err) && pcm->frames() > 0) {
            menuPcm_ = pcm;
            menuLoop_ = double(pcm->frames()) / Mixer::kRate;
            menuBpm_ = 102;  // freakyMenu
            psychMenuMusic_ = true;
            return;
        }
    }
    menuBpm_ = menuTheme().bpm;
    menuJob_ = std::async(std::launch::async, [this] { return library.menuMusic(&menuLoop_); });
}

void App::toggleFullscreen() {
    if (platform::kMobile) return;
    ToggleBorderlessWindowed();
    settings.fullscreen = IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE);
}

int App::run(int argc, char** argv) {
    // The command line; on Android, the options given to the intent instead.
    std::vector<std::string> argStore;
    for (int i = 0; i < argc; ++i) argStore.push_back(argv[i]);
    commandLine = argStore;
    for (std::string& s : platform::launchArgs()) argStore.push_back(std::move(s));
    std::vector<char*> argPtrs;
    for (std::string& s : argStore) argPtrs.push_back(s.data());
    argc = int(argPtrs.size());
    argv = argPtrs.data();
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : ""; };
        if (!std::strcmp(a, "--autoplay")) {
            autoRun.enabled = true;
            autoRun.song = next();
            if (i + 1 < argc && argv[i + 1][0] != '-') autoRun.diff = next();
        } else if (!std::strcmp(a, "--human")) autoRun.botplay = false;
        else if (!std::strcmp(a, "--automation-wall-clock")) autoRun.wallClock = true;
        else if (!std::strcmp(a, "--state")) { autoRun.enabled = true; autoRun.state = next(); }
        else if (!std::strcmp(a, "--shots")) autoRun.shots = parseList(next());
        else if (!std::strcmp(a, "--press")) {
            // "seconds:key,...": enter, esc, up, down, left, right, space, or a letter / digit.
            for (const std::string& item : splitCommas(next())) {
                const size_t c = item.find(':');
                if (c == std::string::npos) continue;
                const std::string k = toLower(trim(item.substr(c + 1)));
                int code = k == "enter" ? KEY_ENTER : k == "esc" ? KEY_ESCAPE : k == "up" ? KEY_UP : k == "down" ? KEY_DOWN
                         : k == "left" ? KEY_LEFT : k == "right" ? KEY_RIGHT : k == "space" ? KEY_SPACE : k == "tab" ? KEY_TAB
                         : k == "del" ? KEY_DELETE : 0;
                if (!code && k.size() >= 2 && k.size() <= 3 && k[0] == 'f' && std::isdigit(static_cast<unsigned char>(k[1])))
                    code = KEY_F1 + std::clamp(std::atoi(k.c_str() + 1), 1, 12) - 1;  // f1 to f12
                if (!code && k.size() == 1 && std::isalnum(static_cast<unsigned char>(k[0]))) code = std::toupper(static_cast<unsigned char>(k[0]));
                if (code) autoRun.presses.push_back({std::atof(item.substr(0, c).c_str()), code});
            }
        }
        else if (!std::strcmp(a, "--click")) {
            for (const std::string& item : splitCommas(next())) {
                Automation::Click c;
                char kind[16] = "";
                if (std::sscanf(item.c_str(), "%lf:%f:%f:%15s", &c.t, &c.x, &c.y, kind) < 3) continue;
                if (kind[0] == 'r') c.button = 1;
                else if (kind[0] == 'w') {
                    c.button = -1;
                    c.wheel = float(std::atof(kind + 1));
                }
                autoRun.clicks.push_back(c);
            }
        }
        else if (!std::strcmp(a, "--shot-prefix")) autoRun.shotPrefix = next();
        else if (!std::strcmp(a, "--quit-after")) autoRun.quitAfter = std::atof(next());
        else if (!std::strcmp(a, "--rate")) mods.rate = clampv(std::atof(next()), 0.5, 2.0);
        else if (!std::strcmp(a, "--mirror")) mods.mirror = true;
        else if (!std::strcmp(a, "--base")) base = next();
        else if (!std::strcmp(a, "--lang")) langArg = next();  // en, pt, es, fr, de, it or auto
        else if (!std::strcmp(a, "--editor")) {
            autoRun.enabled = true;
            autoRun.editorSong = next();
            if (i + 1 < argc && argv[i + 1][0] != '-') autoRun.diff = next();
        } else if (!std::strcmp(a, "--editor-export")) autoRun.editorExport = next();
        else if (!std::strcmp(a, "--list-songs")) listSongs = true;
        else if (!std::strcmp(a, "--check-charts")) checkCharts = true;
        else if (!std::strcmp(a, "--check-scripts")) checkScriptsDir = next();
        else if (!std::strcmp(a, "--count-flp")) countFlp = next();
        else if (!std::strcmp(a, "--with-muted")) countWithMuted = true;  // --count-flp: muted clips counted too
        else if (!std::strcmp(a, "--sha256")) countSha = true;            // --count-flp: the file's SHA-256 too
        else if (!std::strcmp(a, "--no-patterns")) countPatterns = false; // --count-flp: no line per pattern
        else if (!std::strcmp(a, "--convert")) {
            convertIn = next();
            convertOut = next();
        } else if (!std::strcmp(a, "--title")) convertTitle = next();  // the converted chart's song title
        else if (!std::strcmp(a, "--offset")) convertOffsetMs = std::atof(next());  // ms: the converted chart, moved later
        else if (!std::strcmp(a, "--bpm")) convertBpm = std::atof(next());  // an FL Studio project's song tempo
        else if (!std::strcmp(a, "--max-notes")) {  // <out> <from ms> <to ms> [bpm] [title]
            maxNotesOut = next();
            maxNotes.fromMs = std::atof(next());
            maxNotes.toMs = std::atof(next());
            if (i + 1 < argc && argv[i + 1][0] != '-') maxNotes.bpm = std::atof(next());
            if (i + 1 < argc && argv[i + 1][0] != '-') maxNotes.title = next();
        } else if (!std::strcmp(a, "--notes")) maxNotesTotal = next();  // --max-notes' total: digits or 2^N-1, 10^100...
        else if (!std::strcmp(a, "--merge")) {
            mergeOut = next();
            while (i + 1 < argc && argv[i + 1][0] != '-') mergeParts.push_back(argv[++i]);
        } else if (!std::strcmp(a, "--merge-mode")) mergeMode = next();
        else if (!std::strcmp(a, "--merge-go")) autoRun.mergeGo = true;
        else if (!std::strcmp(a, "--autochart-studio")) {
            autoRun.enabled = true;
            autoRun.studioSong = next();
        } else if (!std::strcmp(a, "--sniff-studio")) {
            autoRun.enabled = true;
            autoRun.sniffSong = next();
        } else if (!std::strcmp(a, "--train-autochart")) trainCli = true;
        else if (!std::strcmp(a, "--studio-save")) autoRun.studioSave = true;
        else if (!std::strcmp(a, "--studio-count")) autoRun.studioCount = true;
        else if (!std::strcmp(a, "--make-icon")) makeIconDir = next();
        else if (!std::strcmp(a, "--update")) updateCli = true;  // looks for an update now, without the window
        else if (!std::strcmp(a, "--update-from")) updateApi = next();  // another server than GitHub's API (tests)
        else if (!std::strcmp(a, "--touch")) touchMode = true;
        else if (!std::strcmp(a, "--perf")) perf = true;  // frame times on stdout every second
        else if (!std::strcmp(a, "--render")) renderCli = true;  // record the --autoplay song to renders/
        else if (!std::strcmp(a, "--autochart")) autoChartCli = true;  // the --autoplay song with an AutoChart
        else if (!std::strcmp(a, "--size")) std::sscanf(next(), "%dx%d", &winW_, &winH_);  // e.g. 2400x1080
    }
    if(autoRun.wallClock && (autoRun.song.empty() || !autoRun.enabled || renderCli || !autoRun.botplay)){
        std::fprintf(stderr,"--automation-wall-clock requires non-rendering bot autoplay\n");
        return 2;
    }
    if (!checkScriptsDir.empty()) return checkScripts(checkScriptsDir);  // --check-scripts <folder>
    if (!countFlp.empty()) {  // --count-flp <project.flp> [--with-muted] [--sha256] [--no-patterns]
        FlpCountOptions o;
        o.skipMuted = !countWithMuted;
        o.sha256 = countSha;
        FlpCountResult r;
        std::string err;
        if (!flpCountNotes(countFlp, r, err, o)) {
            std::fprintf(stderr, "%s: %s\n", countFlp.c_str(), err.c_str());
            return 1;
        }
        std::string name = countFlp;
        if (const size_t slash = name.find_last_of("/\\"); slash != std::string::npos) name = name.substr(slash + 1);
        for (const std::string& line : flpCountReport(r, name, countPatterns)) std::printf("%s\n", line.c_str());
        return 0;
    }
    if (!convertIn.empty()) return convertChartFile(convertIn, convertOut, convertTitle, convertOffsetMs, convertBpm);  // --convert <chart> <out> [--title <name>] [--offset <ms>] [--bpm <bpm>]
    if (!maxNotesOut.empty()) {  // --max-notes <out> <from> <to> [bpm] [title] [--notes <total>]
        if (!maxNotesTotal.empty() && !Count::parseExpr(maxNotesTotal, maxNotes.total)) {
            std::fprintf(stderr, "--notes %s: a number of notes is digits, or a power and what is added or taken away (2^65536-1, 10^100)\n",
                         maxNotesTotal.c_str());
            return 2;
        }
        return makeMaxNotesChartFile(maxNotesOut, maxNotes);
    }
    if (!mergeOut.empty()) return mergeChartFiles(mergeOut, mergeParts, mergeMode);  // --merge <out> <parts...>
    if (listSongs) {
        // Prints what the song library finds (no window): --list-songs [--base dir]
        // [--check-charts: load every chart and print its keys and notes, or why it fails]
        if (base.empty()) base = std::string(GetWorkingDirectory()) + "/";
        if (base.back() != '/') base += '/';
        SetTraceLogLevel(LOG_WARNING);
        library.scan(base);
        for (const SongEntry& e : library.songs()) {
            if (e.builtin) continue;
            std::printf("%s\n  title: %s | %s%s\n  audio: %s\n", e.id.c_str(), e.title.c_str(), e.subtitle.c_str(),
                        e.autoChart ? " | AutoChart" : "", e.inst.empty() ? "(none)" : e.inst.c_str());
            if (!e.voices.empty() || !e.voicesP.empty() || !e.voicesO.empty())
                std::printf("  voices: %s\n", (e.voices.empty() ? e.voicesP + " " + e.voicesO : e.voices).c_str());
            std::string meta;
            if (checkCharts && !e.metaPath.empty()) readTextFile(e.metaPath, meta);
            for (size_t i = 0; i < e.diffs.size(); ++i) {
                const std::string path = i < e.chartPaths.size() ? e.chartPaths[i] : "";
                std::printf("  [%s] %s", e.diffs[i].c_str(), path.c_str());
                if (checkCharts && !path.empty()) {
                    Chart c;
                    std::string err;
                    if (loadChartFile(path, e.diffs[i], c, err, meta, 0, true))
                        std::printf("  -> ok %dK, %s notes", c.keys, (c.playerNotes + c.opponentNotes).shown(80, 0).c_str());
                    else
                        std::printf("  -> ERROR %s", err.c_str());
                }
                std::printf("\n");
            }
            if (e.assetRoots.size() > 1)
                for (const std::string& r : e.assetRoots) std::printf("  root %s\n", r.c_str());
        }
        std::printf("%s\n%s", library.report().c_str(), library.installReport().c_str());
        return 0;
    }

    const bool baseGiven = !base.empty();
    if (baseGiven && base.back() != '/' && base.back() != '\\') base += '/';  // --base dir works without the slash too
    if (platform::kMobile) {  // Android: the app's storage; iOS: its Documents (the Files app shows them)
        base = platform::dataDir();
        platform::prepareDataDir(base);
        touchMode = true;
    }
    if (base.empty()) base = GetApplicationDirectory();
    if (!FileExists((base + "assets/fonts/Rajdhani-Bold.ttf").c_str())) {
        std::string cwd = std::string(GetWorkingDirectory()) + "/";
        if (FileExists((cwd + "assets/fonts/Rajdhani-Bold.ttf").c_str())) base = cwd;
    }
    if (!platform::kMobile && !autoRun.enabled) {
        // An update downloaded last time takes its place before anything is
        // loaded; a new program then starts at once (updater.hpp).
        const update::Applied ap = update::applyPending(base);
        if (ap.done) std::printf("[update] %s\n", ap.message.c_str());
        if (ap.done && ap.exeChanged && relaunch(base + update::exeName(), commandLine)) return 0;
        update::removeOldFiles(base);
        startNotice_ = update::takeAppliedNote(base);  // shown on the first screen
    }
    if (updateCli) {
        // godshand --update [--base dir]: the check, download and staging at
        // once; the next start puts the files in place.
        SetTraceLogLevel(LOG_WARNING);
        updater.start(base, GH_VERSION, updateApi.empty() ? std::string(update::kApi) : updateApi);
        updater.wait();
        const update::Status us = updater.status();
        std::printf("[update] %s\n", us.message.c_str());
        return us.stage == update::Stage::Failed ? 1 : 0;
    }
    userDir = base;
    if (!platform::kMobile && !baseGiven && !FileExists((base + "portable.txt").c_str())) {
        const std::string u = platform::userDir();
        std::error_code ec;
        if (!u.empty() && (std::filesystem::create_directories(std::filesystem::path(std::u8string(u.begin(), u.end())), ec), !ec ||
                           DirectoryExists(u.c_str()))) {
            moveInUserData(base, u);
            userDir = u;
        }
    }
    {
        // The engine's intro was removed (issue #36): its video, left by an
        // older version in the game's folder (or copied out of the APK), goes.
        std::error_code ec;
        const std::string v = base + "assets/videos/intro.mpg";
        std::filesystem::remove(std::filesystem::path(std::u8string(v.begin(), v.end())), ec);
        const std::string d = base + "assets/videos";
        std::filesystem::remove(std::filesystem::path(std::u8string(d.begin(), d.end())), ec);  // only when empty
    }
    settings.load(userDir + "settings.cfg");
    if (!langArg.empty()) settings.language = langArg;
    scores.load(userDir + "scores.cfg");
    if (!autoRun.enabled) {  // Freeplay's modifiers and the song last picked, as they were left
        mods.rate = settings.modRate;
        mods.botplay = settings.modBotplay;
        mods.practice = settings.modPractice;
        mods.mirror = settings.modMirror;
        mods.noMultipliers = settings.modNoMultipliers;
        mods.opponentDrain = settings.modOpponentDrain;
        mods.drainLevel = settings.modDrainLevel;
        mods.scrollType = settings.modScrollType;
        mods.scrollValue = settings.modScrollValue;
        freeplayDiff = settings.freeplayDiff;
    }
    // Big charts read once load from here afterwards (chart_stream.hpp).
    setChartCacheDir(userDir + "cache/charts/");
    if (trainCli) {
        // godshand --train-autochart [--base dir]: AutoChart learns from every
        // charted song of the mods, without the window; the game uses the
        // model it saves (Options: AutoChart training).
        SetTraceLogLevel(LOG_WARNING);
        library.scan(base);
        TrainProgress prog;
        std::thread t([&] { trainAutoChart(library.songs(), userDir + "autochart-model.txt", prog); });
        int shown = -1;
        while (prog.running.load() || shown < 0) {
            if (prog.done.load() != shown) {
                shown = prog.done.load();
                std::lock_guard<std::mutex> lk(prog.mtx);
                std::printf("%d/%d songs, %d learned, %d skipped %s\n", shown, prog.total.load(), prog.learned.load(), prog.skipped.load(),
                            prog.current.c_str());
                std::fflush(stdout);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        t.join();
        std::printf("%s (%s)\n", prog.message.c_str(), (userDir + "autochart-model.txt").c_str());
        return 0;
    }

    // iOS: the screen's own pixels (SDL's high-DPI drawable).
    unsigned flags = platform::kAndroid ? 0u : platform::kIOS ? unsigned(FLAG_WINDOW_HIGHDPI) : (FLAG_WINDOW_RESIZABLE | FLAG_MSAA_4X_HINT);
    if (settings.vsync) flags |= FLAG_VSYNC_HINT;
    SetConfigFlags(flags);
    SetTraceLogLevel(LOG_WARNING);
    device::beforeWindow();  // a laptop's fast graphics card, before the OpenGL context exists
    // Android: the whole screen, whatever its size.
    InitWindow(platform::kMobile ? 0 : std::max(320, winW_), platform::kMobile ? 0 : std::max(180, winH_),
               kWindowTitle);
    platform::afterWindowInit();
    platform::setVsync(settings.vsync);  // explicit both ways: some drivers default to on
    device::startGame(frameBudget());    // the system told a game runs (game scheduling, GameMode, performance hints)
    SetExitKey(KEY_NULL);
    if (!platform::kMobile) {
        SetWindowMinSize(640, 360);
        if (settings.fullscreen && !autoRun.enabled) ToggleBorderlessWindowed();
    }

    {
        // Options > Audio latency: the sound card's buffer, set in raylib's
        // raudio.c (patched by CMakeLists.txt) before the device opens.
        static const unsigned kPeriodMs[4] = {3, 5, 10, 20}, kPeriods[4] = {2, 3, 3, 3};
        const int l = clampv(settings.audioLatency, 0, 3);
        GhAudioPeriodMs = kPeriodMs[l];
        GhAudioPeriods = kPeriods[l];
    }
    InitAudioDevice();
    mixer.init(!autoRun.wallClock);
    if(autoRun.wallClock)std::printf("[automation] using steady-clock mixer fallback\n");
    sfxInit();
    applyVolumes();
    gfx::init(base);
    applyLanguage();
    if (!makeIconDir.empty()) {  // godshand --make-icon <folder>
        const bool ok = appicon::exportAll(makeIconDir);
        CloseAudioDevice();
        CloseWindow();
        return ok ? 0 : 1;
    }
    appicon::applyToWindow();  // the window's and the Dock's icon, in the game's own look
    library.scan(base, [](const std::string& zip, double f) {
        // Unpacking a big mod pack takes a while: keep the window alive.
        BeginDrawing();
        ClearBackground(Color{12, 8, 20, 255});
        const char* t1 = TextFormat(i18n::trf("Installing %s"), zip.c_str());
        const int w = GetScreenWidth(), h = GetScreenHeight();
        DrawText(t1, (w - MeasureText(t1, 24)) / 2, h / 2 - 30, 24, RAYWHITE);
        DrawRectangle(w / 4, h / 2 + 10, w / 2, 10, Color{60, 50, 80, 255});
        DrawRectangle(w / 4, h / 2 + 10, int(w / 2 * f), 10, Color{200, 160, 255, 255});
        EndDrawing();
        PollInputEvents();
        SwapScreenBuffer();
    });

    menuBpm_ = menuTheme().bpm;
    findForgeMusic();
    if (settings.psychUi) applyPsychUi();  // chooses the menu music too
    else chooseMenuMusic();

    startTime = now = nowSec();
    if (autoRun.enabled && !autoRun.song.empty()) {
        PlayRequest r;
        r.songId = autoRun.song.find(':') == std::string::npos ? "builtin:" + autoRun.song : autoRun.song;
        r.diff = autoRun.diff;
        r.autoChart = autoChartCli;
        mods.botplay = autoRun.botplay;
        state_ = makePlay(r);
    } else if (!autoRun.editorSong.empty()) state_ = makeChartEditor(autoRun.editorSong, autoRun.diff);
    else if (!autoRun.studioSong.empty()) state_ = makeAutoChartStudio(autoRun.studioSong, 2);  // --autochart-studio <song>
    else if (!autoRun.sniffSong.empty()) state_ = makeSniffStudio(autoRun.sniffSong, autoRun.diff);  // --sniff-studio <song> [--diff <name>]
    else if (autoRun.state == "menu") state_ = makeMainMenu();
    else if (autoRun.state == "freeplay") state_ = makeFreeplay();
    else if (autoRun.state == "render-list" || autoRun.state == "autochart-list" || autoRun.state == "sniff-list") {
        songListMode = autoRun.state == "render-list"      ? SongListMode::Render
                       : autoRun.state == "autochart-list" ? SongListMode::AutoChart
                                                           : SongListMode::Sniff;
        state_ = makeFreeplay();
    }
    else if (autoRun.state == "story") state_ = makeStory();
    else if (autoRun.state == "options") state_ = makeOptions();
    else if (autoRun.state == "credits") state_ = makeCredits();
    else if (autoRun.state == "calibration") state_ = makeCalibration();
    else if (autoRun.state == "modpacks") state_ = makeModPacks();
    else if (autoRun.state == "editors") state_ = makeEditorMenu();
    else if (autoRun.state == "scripts") state_ = makeScriptEditor();
    else if (autoRun.state == "stage-editor") state_ = makeStageEditor();
    else if (autoRun.state == "converter") state_ = makeChartConverter();
    else if (autoRun.state == "json-merge") state_ = makeJsonMerge();
    else if (autoRun.state == "note-colors") state_ = makeNoteColors();
    else if (autoRun.state == "note-skins") state_ = makeNoteSkins();
    else if (autoRun.state == "key-bindings") state_ = makeKeyBindings();
    else if (autoRun.state == "character-editor") state_ = makeCharacterEditor();
    else if (autoRun.state == "stage-editor") state_ = makeStageEditor();
    else if (autoRun.state == "event-editor") state_ = makeEventEditor();
    else state_ = makeTitle();
    state_->enter();
    logScreen(*state_);
    if (!startNotice_.empty()) notify(startNotice_, 10.0);
    if (settings.autoUpdate && !autoRun.enabled) {
        // A newer release, and changes in the mod packs installed (Options: Auto-update).
        updater.start(base, GH_VERSION);
        startPackCheck();
        packNoticePending_ = true;
    }

    double last = nowSec(), nextFrame = last, lastReal = last;
    while (!quit && !WindowShouldClose()) {
        PollInputEvents();
        if (renderer.active()) {
            // Rendering mode: one video frame of game time per loop, as fast
            // as the computer goes (no frame limit, no waiting for the screen).
            // Motion blur: several subframes make up one video frame.
            const double step = renderer.frameTime() / double(renderSubframes());
            renderClock_ += step;
            now = renderClock_;
            input.poll(now);
            if (touchMode) touch.update(input, now);  // STOP on a touchscreen (issue #63)
            dt = step;
            last = now;
            const double real = nowSec();
            if (real > lastReal) fps = fps * 0.95f + float(1.0 / (real - lastReal)) * 0.05f;
            lastReal = real;
            frame();
            continue;
        }
        now = nowSec();
        input.poll(now);
        if (touchMode) touch.update(input, now);
        if (autoRun.enabled) autoPress();
        const int cap = settings.vsync ? 0 : settings.fpsCap;
        if (cap > 0 && now < nextFrame) {
            const double wait = nextFrame - now;
            if (wait > 0.0012) std::this_thread::sleep_for(std::chrono::microseconds(500));
            else std::this_thread::yield();
            continue;
        }
        // Low latency with V-sync: the frame starts as late as it can and
        // still be ready for the next refresh; the keys are read meanwhile.
        if (settings.vsync && settings.lowLatency) {
            if (pacerMonitor_ < 0 || now - pacerCheckAt_ > 1.0) {  // the screen, once a second
                pacerCheckAt_ = now;
                const int monitor = platform::kAndroid ? 0 : GetCurrentMonitor();
                if (monitor != pacerMonitor_) {  // a new screen (or the first): its refresh rate
                    pacerMonitor_ = monitor;
                    pacer_.reset(platform::kAndroid ? 0.0 : double(GetMonitorRefreshRate(monitor)));
                }
            }
            const double wait = pacer_.startAt() - nowSec();
            if (wait > 0.0) {
                if (wait > 0.0012) std::this_thread::sleep_for(std::chrono::microseconds(500));
                else std::this_thread::yield();
                continue;
            }
        } else if (pacerMonitor_ >= 0) {
            pacerMonitor_ = -1;  // measured again when it is turned back on
        }
        if (cap > 0) {
            nextFrame += 1.0 / cap;
            if (now - nextFrame > 0.1) nextFrame = now;
        }
        dt = clampv(now - last, 0.0, 0.1);
        last = now;
        lastReal = nowSec();
        if (dt > 0) fps = fps * 0.95f + float(1.0 / dt) * 0.05f;
        frame();
    }

    device::stopGame();
    discord::stop();
    stopRender();  // closing the game mid-song keeps what was recorded
    VideoRenderer::waitIdle(120);
    state_.reset();
    next_.reset();
    SceneRenderer::releaseKept();
    waitForBackgroundJobs();
    mixer.shutdown();
    psychUi().unload();
    sfxShutdown();
    if (mbFrame_.id) UnloadRenderTexture(mbFrame_);
    if (mbAccum_.id) UnloadRenderTexture(mbAccum_);
    gfx::shutdown();
    CloseAudioDevice();
    CloseWindow();
    if (restartAfterQuit && !platform::kMobile) {
        // UPDATE on the main menu: the game starts again, and that start puts the update in place.
        const std::string exe = currentExePath();
        relaunch(exe.empty() ? base + update::exeName() : exe, commandLine);
    }
    return 0;
}

// How long a frame may take: the frame limit's, or the screen's refresh with V-sync.
double App::frameBudget() const {
    if (settings.vsync || settings.fpsCap <= 0) {
        const int hz = platform::kAndroid ? 60 : GetMonitorRefreshRate(GetCurrentMonitor());
        return 1.0 / double(hz >= 30 ? hz : 60);
    }
    return 1.0 / double(settings.fpsCap);
}

void App::frame() {
    frameStart_ = nowSec();
    input.beginFrame(dt);
    mixer.setHitMode(settings.hitsoundMode);  // Options: Hit sound polyphony
    if (GetScreenWidth() != shownW_ || GetScreenHeight() != shownH_) {
        shownW_ = GetScreenWidth();
        shownH_ = GetScreenHeight();
        platform::log(TextFormat("screen size %dx%d", shownW_, shownH_));
    }
    if (platform::takeResumed()) {
        platform::log("back from the background");
        platform::setVsync(settings.vsync);  // a new surface starts with the system's default
        state_->onResume();
    }
    if (touchMode) touch.setLayout(input, state_->touchLayout(), now);
    if (input.pressed(KEY_F11) || (input.pressed(KEY_ENTER) && (input.isDown(KEY_LEFT_ALT) || input.isDown(KEY_RIGHT_ALT))))
        toggleFullscreen();
    volumeKeys();

    if (!menuPcm_ && menuJob_.valid() &&
        menuJob_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        menuPcm_ = menuJob_.get();
    // PulseForge's tracks arriving (issue #64): each one joins the playlist,
    // and the first takes over from God's Hand's music on a menu.
    if (forgeFetch.started() && forgeFetch.ready() != forgeFetchSeen_) {
        forgeFetchSeen_ = forgeFetch.ready();
        findForgeMusic();
    }
    if (forgeFetch.started() && !forgeFetch.busy() && !forgeFetchDone_) {
        forgeFetchDone_ = true;
        const std::string e = forgeFetch.error();
        platform::log("PulseForge menu music: " + std::to_string(forgeFetch.ready()) + " of " + std::to_string(forgeFetch.total()) +
                      " tracks fetched" + (e.empty() ? std::string() : " (" + e + ")"));
    }
    if (pf::on() && !forgeMusic_ && !forgeTracks.empty() && forgeFetchSeen_ > 0 && state_->wantsMenuMusic() && !fadeDir_)
        chooseMenuMusic();
    if (forgeMusic_ && menuMusic_ && mixer.ended()) {  // PulseForge's playlist: on to another track
        stopMenuMusic();
        if (!nextForgeTrack()) chooseMenuMusic();
    }
    if (state_->wantsMenuMusic() && !fadeDir_) startMenuMusic();

    // Discord status, once a second: what the screen says it is.
    if (now - presenceAt_ >= 1.0 || now < presenceAt_) {
        presenceAt_ = now;
        const std::string id = settings.discord ? std::string(discord::kAppId) : std::string();
        if (id != presenceId_) {
            presenceId_ = id;
            discord::start(id);
        }
        if (!id.empty()) {
            discord::Activity act;
            act.details = "In the menus";
            act.largeText = "God's Hand Engine v" GH_VERSION;
            state_->presence(act);
            discord::set(act);
        }
    }

    const double tUpdate = nowSec();
    if (fadeDir_ == 0) state_->update(dt);
    if (fadeDir_ > 0) {
        fade_ += float(dt / 0.22);
        if (fade_ >= 1.0f) {
            fade_ = 1.0f;
            state_ = std::move(next_);
            if (!state_->keepsPictures()) SceneRenderer::releaseKept();  // a menu: the last song's pictures go
            input.clear();
            state_->enter();
            logScreen(*state_);
            fadeDir_ = -1;
        }
    } else if (fadeDir_ < 0) {
        state_->update(dt);
        fade_ -= float(dt / 0.22);
        if (fade_ <= 0.0f) { fade_ = 0; fadeDir_ = 0; }
    }

    const double tDraw = nowSec();
    // Rendering mode: the frame is drawn into the video's picture, sent to
    // ffmpeg with this frame's audio, and shown scaled in the window.
    const bool rendering = renderer.active();
    const int subs = renderSubframes();
    // Options > Motion blur in a song: the frame is drawn aside and blended in.
    const bool blurLive = !rendering && settings.motionBlur > 0 && state_->motionBlurred() &&
                          blurTargets(GetScreenWidth(), GetScreenHeight());
    if (!blurLive) mbPrimed_ = false;
    if (subs == 1) subframe_ = 0;
    BeginDrawing();
    ClearBackground(BLACK);
    if (rendering) {
        gfx::beginFrameTarget(renderer.target());
        ClearBackground(BLACK);
    } else if (blurLive) {
        gfx::beginFrameTarget(mbFrame_);
        ClearBackground(BLACK);
    }
    state_->draw();
    if (blurLive) {
        gfx::endFrameTarget();
        // The part of each frame that stays: the same whatever the frame rate.
        static const float kKeep[3] = {0.45f, 0.62f, 0.78f};
        const float keep = kKeep[clampv(settings.motionBlur, 1, 3) - 1];
        const float a = mbPrimed_ ? 1.0f - std::pow(keep, float(clampv(dt, 0.0, 0.1) * 60.0)) : 1.0f;
        gfx::blendFrame(mbAccum_, mbFrame_, a);
        mbPrimed_ = true;
        const Texture2D& t = mbAccum_.texture;
        DrawTextureRec(t, {0, 0, float(t.width), -float(t.height)}, {0, 0}, WHITE);
    }
    if (rendering) {
        gfx::drawLetterbox();
        gfx::endFrameTarget();
        bool whole = true;  // a video frame is complete: sent with its audio
        int parts = 1;
        const int sub = subframe_;  // which subframe of its video frame this is
        if (subs > 1 && blurTargets(renderer.target().texture.width, renderer.target().texture.height)) {
            // Real motion blur: the subframes of one video frame averaged
            // (the k-th weighs 1/(k+1)), the average sent as the frame.
            parts = subs;
            gfx::blendFrame(mbAccum_, renderer.target(), 1.0f / float(subframe_ + 1));
            if (++subframe_ < subs) {
                whole = false;
            } else {
                subframe_ = 0;
                gfx::blendFrame(renderer.target(), mbAccum_, 1.0f);
            }
        }
        // Each subframe mixes its share of the frame's sound: the song (its
        // clock is the sound mixed so far) moves on between subframes, so
        // each shows its own moment, and the frame goes out with all of it.
        const unsigned frameN = renderer.audioFramesFor(renderer.frames());
        const unsigned from = unsigned(uint64_t(frameN) * unsigned(sub) / unsigned(parts));
        const unsigned to = unsigned(uint64_t(frameN) * unsigned(sub + 1) / unsigned(parts));
        if (sub == 0) renderAudio_.clear();
        const size_t at = renderAudio_.size();
        renderAudio_.resize(at + size_t(to - from) * 2);
        mixer.mixOffline(renderAudio_.data() + at, to - from);
        if (!whole) {
        } else if (!renderer.captureFrame()) {
            stopRender();
        } else {
            renderer.addAudio(renderAudio_.data(), unsigned(renderAudio_.size() / 2));
        }
        if (renderer.active()) {
            const Texture2D& tex = renderer.target().texture;
            const float sw = float(GetScreenWidth()), sh = float(GetScreenHeight());
            const float s = std::min(sw / float(tex.width), sh / float(tex.height));
            DrawTexturePro(tex, {0, 0, float(tex.width), -float(tex.height)},
                           {(sw - tex.width * s) * 0.5f, (sh - tex.height * s) * 0.5f, tex.width * s, tex.height * s}, {0, 0}, 0, WHITE);
        }
    }
    gfx::beginCanvas();
    if (fade_ > 0) DrawRectangleRec({-10, -10, gfx::W + 20, gfx::H + 20}, gfx::fade(BLACK, fade_));
    drawVolumeTray();
    if (renderer.active()) drawRenderBadge();
    const std::string msg = VideoRenderer::takeMessage();
    if (!msg.empty()) notify(msg, 10.0);
    backgroundNotices();
    if (now < noticeUntil_ && !notice_.empty()) {
        const float al = float(clampv(noticeUntil_ - now, 0.0, 1.0));
        const Vector2 sz = gfx::measure(gfx::FontId::Ui, notice_, 20);
        DrawRectangleRec({gfx::W * 0.5f - sz.x * 0.5f - 12, gfx::H - 44, sz.x + 24, 32}, gfx::fade(BLACK, 0.75f * al));
        gfx::text(gfx::FontId::Ui, notice_, gfx::W * 0.5f, gfx::H - 40, 20, gfx::fade(WHITE, al), gfx::Align::Center, 1.0f);
    }
    gfx::endCanvas();
    gfx::drawLetterbox();
    drawFpsPanel();  // the window's own top left corner, over everything (issue #36)
    if (touchMode) touch.draw();
    EndDrawing();

    if (autoRun.enabled) {
        const double t = now - startTime;
        if (shotIndex_ < autoRun.shots.size() && t >= autoRun.shots[shotIndex_]) {
            TakeScreenshot(TextFormat("%s_%02d.png", autoRun.shotPrefix.c_str(), int(shotIndex_)));
            std::printf("[auto] screenshot %zu at %.2fs\n", shotIndex_, t);
            ++shotIndex_;
        }
        // A recording from the command line (--render) gets --quit-after
        // seconds of video, however long the song takes to load first (on a
        // slow phone the loading alone can take that long). If it cannot
        // start (no ffmpeg) or never does, the time counts from the start.
        double tq = t;
        if (renderCli && renderT0_ >= 0) tq = now - renderT0_;
        else if (renderCli && !renderTried_ && t < autoRun.quitAfter + 300) tq = -1;
        if (autoRun.quitAfter > 0 && tq >= autoRun.quitAfter) quit = true;
    }
    // While recording, the window only needs a preview: showing ~30 frames a
    // second leaves the rest of the time to drawing and encoding.
    const double realNow = nowSec();
    if (!rendering || realNow - lastSwap_ >= 1.0 / 30.0) {
        // Low latency with V-sync: the graphics card finishes the frame (its
        // time is measured), then the game waits until the screen shows it,
        // so no frame waits in the driver's queue.
        const bool pace = settings.vsync && settings.lowLatency && !rendering && pacerMonitor_ >= 0;
#if defined(GH_IOS)
        // Once, after the first seconds: what the frame drew, read back before it is shown.
        if (!screenProbed_ && now - startTime > 8.0) {
            screenProbed_ = true;
            platform::probeScreen();
        }
#endif
        if (pace) platform::gpuFinish();
        const double work = nowSec() - frameStart_;
        if (platform::kAndroid) device::frameWork(work, frameBudget());  // Android's performance hints
        SwapScreenBuffer();
        if (pace) {
            platform::gpuFinish();
            pacer_.shown(nowSec(), work);
        }
        lastSwap_ = realNow;
    }

    // Frame timing: update, draw (including the buffer swap), worst frame of the last second.
    const double tEnd = nowSec();
    const float upd = float((tDraw - tUpdate) * 1000.0), drw = float((tEnd - tDraw) * 1000.0);
    updateMs = updateMs * 0.9f + upd * 0.1f;
    drawMs = drawMs * 0.9f + drw * 0.1f;
    perfWorst_ = std::max(perfWorst_, float(dt * 1000.0));
    frameHist_[frameHistPos_++ % frameHist_.size()] = float(dt * 1000.0);
    perfUpd_ += upd;
    perfDraw_ += drw;
    ++perfFrames_;
    if (now - perfSince_ >= 1.0) {
        worstFrameMs = perfWorst_;
        if (perf && perfFrames_ > 0) {
            const std::string more = state_ ? state_->perfInfo() : std::string();
            std::printf("[perf] %d fps, update %.2f ms, draw %.2f ms, worst frame %.1f ms%s%s\n", perfFrames_,
                        perfUpd_ / perfFrames_, perfDraw_ / perfFrames_, perfWorst_, more.empty() ? "" : ", ", more.c_str());
            std::fflush(stdout);
        }
        perfSince_ = now;
        perfFrames_ = 0;
        perfUpd_ = perfDraw_ = perfWorst_ = 0;
    }
}

// ------------------------------------------------------------ FPS panel --

void App::drawFpsPanel() {
    const Settings& s = settings;
    const bool rec = renderer.active();  // Render Mode: the video's size and frame rate in the corner
    fpsPanelBottom_ = 0;
    fpsPanelRect_ = {};
    if (!rec && !s.showFps && !s.fpsMemory && !s.fpsFrameTimes && !s.fpsUsage && !s.fpsHardware) return;
    // Memory and processor use change slowly and cost a system call to read:
    // twice a second is enough.
    if ((s.fpsMemory || s.fpsUsage) && now - statsAt_ >= 0.5) {
        const double cpu = sysinfo::processCpuSeconds(), wall = nowSec();
        if (statsAt_ > 0 && wall > cpuAt_) {
            const int threads = std::max(1, sysinfo::hardware().threads);
            cpuUse_ = float(std::clamp((cpu - cpuSecs_) / (wall - cpuAt_) / threads * 100.0, 0.0, 100.0));
        }
        cpuSecs_ = cpu;
        cpuAt_ = wall;
        memNow_ = sysinfo::processMemory();
        memPeak_ = std::max<unsigned long long>(sysinfo::peakProcessMemory(), memNow_);
        if (s.fpsUsage) {
            sysUsed_ = sysinfo::systemMemoryUsed();
            const sysinfo::GpuUse g = sysinfo::gpuUse();
            gpuBusy_ = g.busy;
            gpuReady_ = g.ready;
            vramUsed_ = g.memUsed;
            vramTotal_ = g.memTotal;
            vramFree_ = g.memFree;
        }
        statsAt_ = now;
    }
    // The panel is drawn into a picture of its own ten times a second and the
    // picture put on the screen every frame (issue #36): its text, outlines
    // and graph cost nothing per frame, however many lines it shows.
    const float cs = gfx::canvasScale();
    const int flags = int(s.showFps) | int(s.fpsMemory) << 1 | int(s.fpsFrameTimes) << 2 | int(s.fpsUsage) << 3 | int(s.fpsHardware) << 4 |
                      int(rec) << 5;
    if (now - fpsPanelAt_ >= 0.1 || now < fpsPanelAt_ || cs != fpsPanelScale_ || flags != fpsPanelFlags_) {
        fpsPanelAt_ = now;
        fpsPanelScale_ = cs;
        fpsPanelFlags_ = flags;
        refreshFpsPanel();
    }
    if (!fpsPanelRt_.id || fpsPanelW_ <= 0) return;
    // The window's top left corner on computers (not the game picture's,
    // which sits between black bars on screens of other shapes), in window
    // pixels; the game picture's on phones; below the touch buttons when they
    // sit in that corner.
    const float pw = fpsPanelW_ * cs, ph = fpsPanelH_ * cs;
    float px = 2, py = 2;
    if (platform::kAndroid) {
        // A phone's corners are round and its edges can hold a camera: the
        // window's corner may be out of sight (issue #36). The game picture's
        // corner, a little in from it, is always on the screen.
        const Vector2 o = gfx::canvasOrigin();
        const float m = std::max(8.0f, float(GetScreenHeight()) * 0.03f);
        px = std::max(px, o.x + m);
        py = std::max(py, o.y + m);
    }
    if (touchMode) {
        std::vector<Rectangle> keys;
        touch.buttonRects(keys);
        for (const Rectangle& r : keys)
            if (r.x < px + pw && r.x + r.width > px && r.y < py + ph && r.y + r.height > py) py = std::max(py, r.y + r.height + 4);
    }
    // A render texture holds its picture upside down, at its top: what was
    // drawn at its top is its last rows. The panel is read from there,
    // whatever size the texture was made at.
    const Texture2D& t = fpsPanelRt_.texture;
    DrawTexturePro(t, {0, float(t.height) - ph, pw, -ph}, {px, py, pw, ph}, {0, 0}, 0, WHITE);
    if (!rec) {
        fpsPanelBottom_ = py + ph;
        fpsPanelRect_ = {px, py, pw, ph};
    }
}

// The panel's picture: its lines (wrapped to the screen), sized to fit them.
void App::refreshFpsPanel() {
    const Settings& s = settings;
    std::vector<std::pair<std::string, Color>> lines;
    const Color dim{205, 205, 215, 255};
    if (renderer.active()) {  // recording: the video's resolution and frame rate
        const RenderOptions& o = renderer.options();
        lines.push_back({TextFormat("REC %dx%d  %d FPS", o.width, o.height, o.fps), Color{255, 110, 110, 255}});
    }
    if (s.showFps) {
        // Red at half the frame limit or under, as Psych's counter.
        const int f = int(fps + 0.5f);
        int cap = s.fpsCap > 0 && !s.vsync ? s.fpsCap : GetMonitorRefreshRate(GetCurrentMonitor());
        if (cap <= 0) cap = 60;
        lines.push_back({TextFormat("%d FPS", f), f <= cap / 2 ? Color{255, 90, 90, 255} : WHITE});
    }
    if (s.fpsMemory)
        lines.push_back({"Memory: " + (memNow_ ? sysinfo::formatBytes(memNow_) : std::string("?")) +
                             (memPeak_ ? "  (peak " + sysinfo::formatBytes(memPeak_) + ")" : std::string()),
                         dim});
    if (s.fpsFrameTimes)
        lines.push_back({TextFormat("Frame %.2f ms  update %.2f  draw %.2f  worst %.1f", dt * 1000.0, updateMs, drawMs, worstFrameMs), dim});
    const sysinfo::Hardware& hw = sysinfo::hardware();
    if (s.fpsUsage) {
        std::string l = TextFormat(i18n::trf("CPU %.0f%% of %d threads"), cpuUse_, hw.threads);
        if (hw.totalRam) l += "   RAM " + (sysUsed_ ? sysinfo::formatBytes(sysUsed_) + " / " : std::string()) + sysinfo::formatBytes(hw.totalRam);
        lines.push_back({l, dim});
        // The graphics card: how busy it is and its memory, as far as the
        // system and the driver say (Windows' GPU counters, AMD and NVIDIA on
        // Linux, macOS, Adreno and Mali phones; NVIDIA's and AMD's OpenGL for
        // the memory).
        std::string gl = gpuBusy_ >= 0 ? TextFormat("GPU %.0f%%", gpuBusy_) : std::string("GPU");
        if (vramUsed_ && vramTotal_) gl += "   VRAM " + sysinfo::formatBytes(vramUsed_) + " / " + sysinfo::formatBytes(vramTotal_);
        else if (vramUsed_) gl += "   VRAM " + sysinfo::formatBytes(vramUsed_) + " in use";
        else if (vramFree_) gl += "   VRAM " + sysinfo::formatBytes(vramFree_) + " free";
        if (gl == "GPU") gl += gpuReady_ ? " use: not reported by this system" : " ...";
        lines.push_back({gl, dim});
    }
    if (s.fpsHardware) {
        lines.push_back({hw.cpu, dim});
        if (!hw.gpu.empty()) lines.push_back({hw.gpu, dim});
        if (!hw.gl.empty()) lines.push_back({"OpenGL " + hw.gl, dim});
        if (!hw.os.empty()) lines.push_back({hw.os, dim});
        if (!device::status().empty()) lines.push_back({"Game mode: " + device::status(), dim});
    }
    // The panel fits what it shows (issue #36): no line is cut short; one
    // wider than the screen wraps at its spaces. The FPS in 18 pixels, the
    // rest in 14.
    const float size = 14, lineH = 16, firstSize = 18, firstH = 21, maxW = float(gfx::W) - 24;
    const bool fpsFirst = s.showFps;
    std::vector<std::pair<std::string, Color>> fit;
    std::vector<bool> big;
    for (size_t i = 0; i < lines.size(); ++i) {
        const float sz = i == 0 && fpsFirst ? firstSize : size;
        std::string rest = lines[i].first;
        bool wrapped = false;
        while (gfx::measure(gfx::FontId::Ui, rest, sz).x > maxW) {
            size_t cut = std::string::npos;  // the last space that keeps the line narrow enough
            for (size_t sp = rest.find(' ', 1); sp != std::string::npos; sp = rest.find(' ', sp + 1)) {
                if (gfx::measure(gfx::FontId::Ui, rest.substr(0, sp), sz).x > maxW) break;
                cut = sp;
            }
            if (cut == std::string::npos) break;  // one long word: it stays whole
            fit.push_back({rest.substr(0, cut), lines[i].second});
            big.push_back(i == 0 && fpsFirst);
            const size_t next = rest.find_first_not_of(' ', cut);
            rest = next == std::string::npos ? std::string() : "  " + rest.substr(next);
            wrapped = true;
        }
        if (!rest.empty() || !wrapped) {
            fit.push_back({rest, lines[i].second});
            big.push_back(i == 0 && fpsFirst);
        }
    }
    lines.swap(fit);
    float w = 0, textH = 0;
    for (size_t i = 0; i < lines.size(); ++i) {
        w = std::max(w, gfx::measure(gfx::FontId::Ui, lines[i].first, big[i] ? firstSize : size).x);
        textH += big[i] ? firstH : lineH;
    }
    const float graphW = 200, graphH = s.fpsFrameTimes ? 36.0f : 0.0f;
    if (graphH > 0) w = std::max(w, graphW);
    const bool panel = lines.size() > 1 || graphH > 0;
    // It grows at once and shrinks only by more than a few pixels, so that
    // numbers whose width changes do not make it twitch.
    const float wantW = w + 12, wantH = textH + graphH + 6;
    if (wantW > fpsPanelW_ || fpsPanelW_ - wantW > 24) fpsPanelW_ = wantW;
    fpsPanelH_ = wantH;
    const float cs = fpsPanelScale_;
    const int rw = std::max(1, int(std::ceil(fpsPanelW_ * cs))), rh = std::max(1, int(std::ceil(fpsPanelH_ * cs)));
    if (!fpsPanelRt_.id || fpsPanelRt_.texture.width < rw || fpsPanelRt_.texture.height < rh) {
        if (fpsPanelRt_.id) UnloadRenderTexture(fpsPanelRt_);
        fpsPanelRt_ = LoadRenderTexture(std::max(rw, 256), std::max(rh, 64));
        SetTextureFilter(fpsPanelRt_.texture, TEXTURE_FILTER_BILINEAR);
    }
    if (!fpsPanelRt_.id) return;
    gfx::beginTexture(fpsPanelRt_);  // into the picture, at the window's scale
    ClearBackground(BLANK);
    Camera2D cam{};
    cam.zoom = cs;
    BeginMode2D(cam);
    if (panel) DrawRectangleRec({0, 0, fpsPanelW_, fpsPanelH_}, gfx::fade(BLACK, 0.55f));
    float y = 3;
    for (size_t i = 0; i < lines.size(); ++i) {
        gfx::text(gfx::FontId::Ui, lines[i].first, 6, y, big[i] ? firstSize : size, lines[i].second, gfx::Align::Left, 1.5f);
        y += big[i] ? firstH : lineH;
    }
    if (graphH > 0) {
        // One bar per frame (the newest on the right), 0 to 50 ms high; green
        // under 17 ms (60 FPS), yellow under 34, red above.
        const float gx = 6, gy = y + 2, gh = graphH - 6;
        DrawRectangleRec({gx, gy, graphW, gh}, gfx::fade(BLACK, 0.4f));
        DrawLineEx({gx, gy + gh - gh * 16.7f / 50.0f}, {gx + graphW, gy + gh - gh * 16.7f / 50.0f}, 1, gfx::fade(WHITE, 0.25f));
        const size_t n = frameHist_.size();
        const size_t skip = n > size_t(graphW) ? n - size_t(graphW) : 0;  // the last 200 frames
        for (size_t i = skip; i < n; ++i) {
            const float ms = frameHist_[(frameHistPos_ + i) % n];
            if (ms <= 0) continue;
            const float hgt = std::min(gh, gh * ms / 50.0f);
            const Color c = ms < 17.5f ? Color{110, 230, 120, 255} : (ms < 34.0f ? Color{255, 210, 90, 255} : Color{255, 90, 90, 255});
            DrawRectangleRec({gx + float(i - skip), gy + gh - hgt, 1, hgt}, c);
        }
    }
    EndMode2D();
    gfx::endTexture();
}

// -------------------------------------------------------- rendering mode --

bool App::wantsRender() const { return renderCli; }  // Render Mode itself is PlayRequest::render

bool App::startRender(const std::string& title, const std::string& diff) {
    if (renderer.active()) return true;
    renderTried_ = true;
    if (!ffmpegProbed_ && !platform::kMobile) {  // Android uses the phone's own encoders; iOS runs no ffmpeg
        ffmpegPath_ = findProgram(base, "ffmpeg", "-version");
        ffmpegProbed_ = true;
    }
    if (ffmpegPath_.empty() && !platform::kMobile) {
        notify("Rendering mode needs ffmpeg: put ffmpeg next to the game, or install it", 10.0);
        return false;
    }
    static const int kSizes[4][2] = {{1280, 720}, {1920, 1080}, {2560, 1440}, {3840, 2160}};
    RenderOptions o;
    const int sz = clampv(settings.renderSize, 0, 3);
    o.width = kSizes[sz][0];
    o.height = kSizes[sz][1];
    o.fps = settings.renderFps;
    o.encoder = settings.renderEncoder;
    o.bitrateMbps = settings.renderBitrate;
    o.audio = settings.renderAudio;
    // "Song (Hard) 2026-11-12 15-04-05", without characters file systems refuse.
    char stamp[32];
    const std::time_t tt = std::time(nullptr);
    std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H-%M-%S", std::localtime(&tt));
    std::string name;
    for (unsigned char c : title + " (" + diff + ") " + stamp)
        name += (c < 32 || std::strchr("<>:\"/\\|?*", int(c))) ? '_' : char(c);
    if (name.size() > 150) name = name.substr(name.size() - 150);
    std::string err;
    if (!renderer.start(ffmpegPath_, base + "renders/" + trim(name), o, err)) {
        notify("Rendering mode: " + err, 10.0);
        return false;
    }
    mixer.setOffline(true);
    renderClock_ = now;
    renderT0_ = now;
    renderStartReal_ = nowSec();
    lastSwap_ = 0;
    platform::log("rendering " + title + " " + diff + TextFormat(" at %dx%d, %d fps", o.width, o.height, o.fps));
    return true;
}

void App::stopRender() {
    if (!renderer.active()) return;
    std::string err;
    const std::string path = renderer.finish(err);
    mixer.setOffline(false);
    // The game's clock goes on from where the video ended - for the audio
    // thread, the keys and the touches too (issue #66).
    clockShift().store(clockShift().load() + (now - nowSec()));
    renderLabel.clear();
    if (path.empty()) notify("Rendering mode: " + err, 10.0);
    else std::printf("[render] %s\n", path.c_str());
}

int App::renderSubframes() const {
    if (!renderer.active() || settings.motionBlur <= 0 || !state_ || !state_->motionBlurred()) return 1;
    return 1 << clampv(settings.motionBlur, 1, 3);  // 2, 4, 8
}

// The motion blur's two pictures, at this size (made again when it changes).
bool App::blurTargets(int w, int h) {
    if (w <= 0 || h <= 0) return false;
    if (mbFrame_.id && mbFrame_.texture.width == w && mbFrame_.texture.height == h) return true;
    if (mbFrame_.id) UnloadRenderTexture(mbFrame_);
    if (mbAccum_.id) UnloadRenderTexture(mbAccum_);
    mbFrame_ = LoadRenderTexture(w, h);
    mbAccum_ = LoadRenderTexture(w, h);
    mbPrimed_ = false;
    subframe_ = 0;
    return mbFrame_.id && mbAccum_.id;
}

// --press: one key at a time, held for a frame.
void App::autoPress() {
    if (autoRun.held) {
        input.setVirtual(autoRun.held, false, now);
        autoRun.held = 0;
        return;
    }
    if (autoRun.pressIndex < autoRun.presses.size() && now - startTime >= autoRun.presses[autoRun.pressIndex].first) {
        autoRun.held = autoRun.presses[autoRun.pressIndex++].second;
        input.setVirtual(autoRun.held, true, now);
    }
    // --click: the pointer goes there (canvas coordinates), then the button or the wheel.
    while (autoRun.clickIndex < autoRun.clicks.size() && now - startTime >= autoRun.clicks[autoRun.clickIndex].t) {
        const Automation::Click& c = autoRun.clicks[autoRun.clickIndex++];
        const Vector2 o = gfx::canvasOrigin();
        const float s = gfx::canvasScale();
        SetMousePosition(int(o.x + c.x * s), int(o.y + c.y * s));
        if (c.button < 0) input.injectWheel(c.wheel);
        else input.injectClick(c.button);
    }
}

// Said once each: an update ready to install, mod packs changed on the release.
void App::backgroundNotices() {
    if (now - backgroundAt_ < 0.25) return;
    backgroundAt_ = now;
    const update::Status us = updater.status();
    if (us.stage != noticedStage_) {
        noticedStage_ = us.stage;
        if (us.stage == update::Stage::Ready) notify(us.message, 12.0);
        if (us.stage == update::Stage::Failed || us.stage == update::Stage::UpToDate) std::printf("[update] %s\n", us.message.c_str());
    }
    int changed = 0;
    {
        // Only the check at start: MOD PACKS shows what its own checks find.
        std::lock_guard<std::mutex> lk(packCheck->m);
        if (!packNoticePending_ || !packCheck->done) return;
        packNoticePending_ = false;
        changed = packCheck->changed();
    }
    if (changed > 0 && !(us.stage == update::Stage::Ready && now < noticeUntil_))
        notify(std::to_string(changed) + " mod pack(s) changed on the release since you installed them: MOD PACKS (Freeplay: M) "
               "shows what changed, to install or remove.", 12.0);
}

void App::notify(const std::string& text, double seconds) {
    notice_ = text;
    noticeUntil_ = now + seconds;
}

void App::drawRenderBadge() {
    const double real = std::max(1e-3, nowSec() - renderStartReal_);
    const double video = double(renderer.frames()) * renderer.frameTime();
    const int vs = int(video);
    std::string s = TextFormat("REC  %d:%02d", vs / 60, vs % 60);
    if (!renderLabel.empty()) s += "  |  song " + renderLabel;
    s += TextFormat(i18n::trf("  |  %.2fx real time  |  %s"), video / real, i18n::trf(touchMode ? "STOP ends it" : "ESC stops"));
    // At the top, in the middle: the FPS counter keeps its corner.
    const Vector2 sz = gfx::measure(gfx::FontId::Ui, s, 18);
    const float w = sz.x + 40, x = (gfx::W - w) * 0.5f;
    DrawRectangleRec({x, 8, w, 28}, gfx::fade(BLACK, 0.7f));
    const float blink = std::fmod(float(real), 1.0f) < 0.5f ? 1.0f : 0.35f;
    DrawCircleV({x + 16, 22}, 7, gfx::fade(Color{230, 40, 50, 255}, blink));
    gfx::text(gfx::FontId::Ui, s, x + 30, 12, 18, WHITE, gfx::Align::Left, 1.0f);
}

// ------------------------------------------------------- shared visuals --

float menuPulse() {
    const double b = app().menuBeat();
    const double frac = b - std::floor(b);
    return float(std::exp(-frac * 6.0));
}

namespace {

constexpr Color rgb3(int r, int g, int b) { return Color{(unsigned char)r, (unsigned char)g, (unsigned char)b, 255}; }

}  // namespace

// The menus' backdrop, retro: a night sky of twinkling stars over a striped
// sun, a grid floor running at you on the beat, and glassy cubes turning in
// the air, mirrored in the floor. tintHex colours the whole scene.
static void drawMenuScene(double now, unsigned tintHex, float pulse) {
    const Color tint = gfx::rgb(tintHex);
    const float t = float(now);
    constexpr float kHorizon = 468.0f;
    const Color skyTop = gfx::mix(rgb3(6, 4, 22), tint, 0.10f), skyLow = gfx::mix(rgb3(70, 18, 86), tint, 0.40f);
    gfx::gradientRect({-20, -20, gfx::W + 40, kHorizon + 22}, skyTop, skyLow);

    // Stars: a round centre and a ray along each axis, twinkling.
    Rng rng(77);
    for (int i = 0; i < 44; ++i) {
        const float x = float(rng.uniform() * gfx::W), y = float(rng.uniform() * (kHorizon - 70));
        const float u = float(rng.uniform());
        const float r = 1.6f + u * u * 7.5f;
        const float phase = float(rng.uniform() * 6.2831853), speed = float(0.8 + rng.uniform() * 2.4);
        const float tw = 0.5f + 0.5f * std::sin(t * speed + phase);
        const Color c = i % 5 == 0 ? gfx::mix(WHITE, tint, 0.45f) : WHITE;
        gfx::star({x, y}, r * (0.7f + 0.3f * tw + 0.25f * pulse), gfx::fade(c, 0.3f + 0.7f * tw));
    }

    // The sun on the horizon, cut by stripes near its base.
    const Vector2 sun{640, kHorizon - 34};
    const float sunR = 150 + 6 * pulse;
    gfx::glow(sun, sunR * 1.9f, gfx::fade(gfx::mix(Color{255, 120, 170, 255}, tint, 0.3f), 0.35f));
    DrawCircleGradient(int(sun.x), int(sun.y), sunR, gfx::fade(Color{255, 226, 90, 255}, 0.85f),
                       gfx::fade(gfx::mix(Color{255, 70, 150, 255}, tint, 0.25f), 0.85f));
    for (int k = 0; k < 6; ++k) {
        const float y = sun.y + 18 + k * 22 + std::fmod(t * 8.0f, 22.0f);
        const float h = 3 + k * 2.2f;
        DrawRectangleRec({sun.x - sunR - 4, y, sunR * 2 + 8, h}, gfx::mix(skyTop, skyLow, saturate(y / kHorizon)));
    }

    // The floor: a grid running toward you, a little faster on the beat.
    gfx::gradientRect({-20, kHorizon, gfx::W + 40, gfx::H - kHorizon + 20}, gfx::mix(rgb3(24, 6, 36), tint, 0.22f),
                      rgb3(4, 2, 12));
    const Color line = gfx::mix(Color{255, 80, 200, 255}, tint, 0.35f);
    BeginBlendMode(BLEND_ADDITIVE);
    const float run = std::fmod(t * 0.55f, 1.0f);
    for (int i = 0; i < 16; ++i) {
        const float z = float(i) + 1.0f - run;  // depth: the lines come closer and spread apart
        const float y = kHorizon + 260.0f / z - 6.0f;
        if (y < kHorizon || y > gfx::H + 4) continue;
        DrawLineEx({-20, y}, {gfx::W + 20, y}, 1.5f + 1.5f / z, gfx::fade(line, std::min(0.75f, 0.12f + 0.9f / z) * (0.8f + 0.4f * pulse)));
    }
    for (int i = -16; i <= 16; ++i)
        DrawLineEx({640.0f + i * 34.0f, kHorizon}, {640.0f + i * 300.0f, gfx::H + 20.0f}, 1.6f, gfx::fade(line, 0.32f + 0.2f * pulse));
    DrawLineEx({-20, kHorizon}, {gfx::W + 20, kHorizon}, 2.5f, gfx::fade(line, 0.9f));
    EndBlendMode();

    // Cubes turning in the air, each with its reflection in the floor.
    static const Color kCubeColors[5] = {{255, 79, 163, 255}, {40, 220, 255, 255}, {130, 255, 90, 255}, {170, 100, 255, 255},
                                         {255, 222, 64, 255}};
    for (int i = 0; i < 6; ++i) {
        const float fi = float(i);
        const float x = std::fmod(90.0f + fi * 223.0f + t * (9.0f + fi * 2.0f), gfx::W + 200.0f) - 100.0f;
        const float y = 150.0f + std::fmod(fi * 97.0f, 230.0f) + std::sin(t * 0.7f + fi * 1.7f) * 14.0f;
        const float size = (46.0f + std::fmod(fi * 37.0f, 60.0f)) * (1.0f + 0.06f * pulse);
        const float ax = t * (0.35f + 0.08f * fi) + fi, ay = t * (0.5f - 0.05f * fi) + fi * 2.0f;
        const Color c = gfx::mix(kCubeColors[i % 5], tint, 0.25f);
        gfx::cube({x, y}, size, ax, ay, c, 0.22f, true, kHorizon + 8.0f);
        gfx::cube({x, y}, size, ax, ay, c, 0.85f, false, kHorizon);
    }
}

void drawMenuBackground(double now, unsigned tintHex, float pulse) {
    if (pf::on()) {  // PulseForge's look: its gradient, header band and motes
        pf::background(now);
        return;
    }
    // The Psych look (issue #36): every other screen over menuDesat, in its colour.
    const auto scene = [&] {
        if (pm::on()) pm::background(pm::kDesat, gfx::mix(gfx::rgb(tintHex), WHITE, 0.15f));
        else drawMenuScene(now, tintHex, pulse);
    };
    if (app().settings.menuBlur) gfx::drawBlurred(scene);  // Options: Menu background blur
    else scene();
}

}  // namespace gh
