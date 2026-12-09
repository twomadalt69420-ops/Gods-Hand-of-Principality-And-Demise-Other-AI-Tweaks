// God's Hand of Principality and Demise. Copyright (c) 2026 deatuamae67-crypto.
// All rights reserved; see LICENSE. Forking is not allowed: contribute through issues.

// Application shell: main loop, global services and the game-state machine.
#pragma once

#include <array>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "audio.hpp"
#include "count_charts.hpp"
#include "frame_pacer.hpp"
#include "input.hpp"
#include "library.hpp"
#include "render_mode.hpp"
#include "session.hpp"
#include "discord_rpc.hpp"
#include "forge_fetch.hpp"
#include "settings.hpp"
#include "touch_ui.hpp"
#include "mod_sync.hpp"
#include "updater.hpp"

namespace gh {

class State {
public:
    virtual ~State() = default;
    virtual void enter() {}
    virtual void update(double dt) = 0;
    virtual void draw() = 0;
    virtual bool wantsMenuMusic() const { return true; }
    // On-screen buttons for touchscreens (arrows, OK and BACK by default).
    virtual TouchLayout touchLayout() const { return {}; }
    // The app came back from the background (Android).
    virtual void onResume() {}
    // This screen uses the key itself (a lane, typing, rebinding), so the
    // game-wide volume keys leave it alone.
    virtual bool keyReserved(int key) const { return false; }
    // More for godshand --perf (a song: how its notes were drawn).
    virtual std::string perfInfo() const { return {}; }
    // A song: the pictures of the last one may stay uploaded for it (other
    // screens free them; see SceneRenderer::releaseKept).
    virtual bool keepsPictures() const { return false; }
    // A song: Options > Motion blur applies to it.
    virtual bool motionBlurred() const { return false; }
    // Discord status (Options): what this screen is ("In the menus" unless it says).
    virtual void presence(discord::Activity& a) const {}
};

struct Modifiers {
    double rate = 1.0;
    bool botplay = false, practice = false, mirror = false;
    // Scroll speed, as Psych's gameplay changers: 0 the chart's (or Options'),
    // 1 that times scrollValue, 2 scrollValue whatever the chart says.
    int scrollType = 0;
    double scrollValue = 1.0;
    // Note multipliers off (issue #58): Change Note Multiplier events do
    // nothing and compressed spam counts each of its notes once, as WR mode plays.
    bool noMultipliers = false;
    // JS Engine's Opponent Health Drain and Health Drain Level (issues #59 and #65).
    bool opponentDrain = false;
    double drainLevel = 1.0;
};

// The window's name (a song can rename it while it plays).
inline constexpr const char* kWindowTitle = "God's Hand of Principality and Demise";

struct PlayRequest {
    std::string songId, diff;
    bool story = false;
    bool render = false;     // Render Mode (main menu): the song plays by itself and is recorded to a video
    bool autoChart = false;  // AutoChart (main menu): a chart made from the song's audio, whatever charts it has
    std::string replayPath;  // watch this replay instead of playing
    // The chart editor's full preview (issue #36): the song plays itself in a
    // window of the editor, from previewFromMs on, with the editor's chart
    // (chartFile) and its clock; no sound, no input, no other screen.
    bool preview = false;
    std::string chartFile;
    double previewFromMs = 0;
    std::vector<std::string> storyQueue;  // songs still to play after this one
    long long storyScore = 0;
    long long storyMisses = 0;
    int storySongs = 0;
    double storyAccSum = 0;
};

struct ResultData {
    PlayRequest req;
    std::string title, diff;
    ScoreCount score;
    double acc = 0;
    Count misses, maxCombo;
    std::array<Count, kRatingCount> counts{};
    Count totalNotes;  // player notes in the chart, stacked ones included
    Count opponentHits, opponentNotes;  // the opponent's side, for the "both sides" note count
    std::string rank, clear;
    std::vector<Session::HitError> errors;
    double lengthMs = 1;
    bool newBest = false, botplay = false, practice = false, replay = false;
    std::string replayPath;  // replay saved for this run ("" if none)
    double rate = 1.0;
    unsigned color = 0xFFFFFF;
};

// The installed mod packs compared with the mods release (mod_sync.hpp): at
// start (Options: Auto-update) and on MOD PACKS. Its thread keeps only this.
struct PackCheck {
    mutable std::mutex m;
    bool running = false, done = false, ok = false;
    int generation = 0;  // one more each time a check ends
    std::vector<modsync::PackStatus> packs;
    std::string message;  // why it could not look
    int changed() const;  // packs changed on the release, or gone from it
};

class App {
public:
    std::string base;  // folder with assets/, songs/, mods/ (ends with '/')
    // Settings, scores, script save data (saves/) and replays (replays/): the
    // system's per-user folder, so updating the game keeps them; the game's
    // own folder with portable.txt in it, with --base, and on Android.
    std::string userDir;
    bool listSongs = false;
    bool checkCharts = false;  // --check-charts with --list-songs
    std::string checkScriptsDir;  // --check-scripts <folder>
    std::string convertIn, convertOut;  // --convert <chart> <out.ghn|.ghc|.ghb|.bin|.thr>
    std::string langArg;                // --lang <code>: the language to speak (kept in the settings)
    double convertBpm = 0;              // --bpm <bpm>: an FL Studio project's song tempo (SNIFF's BPM)
    std::string convertTitle;           // --title <name>: the converted chart's song title
    double convertOffsetMs = 0;         // --offset <ms>: the converted chart, moved later
    // --count-flp <project.flp> [--with-muted] [--sha256] [--no-patterns]: the
    // notes an FL Studio project plays (issue #97), without the window.
    std::string countFlp;
    bool countWithMuted = false, countSha = false, countPatterns = true;
    std::string maxNotesOut;             // --max-notes <out.ghn|.ghc|.ghb> <from ms> <to ms> [bpm] [title]
    std::string maxNotesTotal;           // --notes <total>: its notes (2^65,536 - 1 unless given; digits or 2^N-1, 10^100...)
    MaxNotesSpec maxNotes;
    // --merge <out.json> <part> <part> ... [--merge-mode auto|overlay|append]:
    // JSON merging without the window.
    std::string mergeOut, mergeMode = "auto";
    std::vector<std::string> mergeParts;
    bool trainCli = false;  // --train-autochart: AutoChart learns from every charted song (no window)
    std::string makeIconDir;      // --make-icon <folder>: the icon's pictures (tools/make_icons.py)
    bool updateCli = false;       // --update: look for a newer release, download and stage it, no window
    std::string updateApi;        // --update-from <url>: the API's address instead of GitHub's (tests)
    bool autoChartCli = false;    // --autochart: the --autoplay song played with an AutoChart
    double frameBudget() const;   // seconds a frame may take (frame limit or the screen's refresh)
    Settings settings;
    Scores scores;
    Library library;
    Mixer mixer;
    Input input;
    TouchUi touch;
    bool touchMode = false;  // on-screen buttons (Android, or --touch)
    Modifiers mods;
    double now = 0, dt = 0, startTime = 0;
    float fps = 0;
    bool quit = false;
    // Frame timing (ms, smoothed) for the debug overlay; --perf prints it every second.
    bool perf = false;
    float updateMs = 0, drawMs = 0, worstFrameMs = 0;

    // remembered menu positions
    int mainSel = 0, freeplaySel = 0, freeplayDiff = 1, storyDiff = 1;
    // What FREEPLAY, RENDER MODE or AUTOCHART on the main menu opened the song list for.
    enum class SongListMode { Play, Render, AutoChart, Sniff } songListMode = SongListMode::Play;

    struct Automation {
        bool enabled = false;
        std::string song, diff = "Hard", state;
        std::vector<double> shots;
        std::string shotPrefix = "shot";
        double quitAfter = -1;
        bool botplay = true;
        bool wallClock = false; // automation only; bypass unpaced CI audio sink
        std::string editorSong, editorExport;  // --editor <song> [diff], --editor-export <file>
        bool mergeGo = false;  // --state json-merge --merge-go: merges the parts in merge/ once they are read
        std::string studioSong;  // --autochart-studio <song id>: the AutoChart screen for it
        std::string sniffSong;   // --sniff-studio <song id>: the SNIFF screen for it (--diff: its difficulty)
        bool studioSave = false;  // --studio-save: it saves the first chart it makes
        bool studioCount = false;  // --studio-count: it counts the first file's notes (COUNT)
        // --press "2.5:enter,3:right": keys pressed at those seconds (screenshots of what they open).
        std::vector<std::pair<double, int>> presses;
        size_t pressIndex = 0;
        int held = 0;
        // --click "2:900:60,3:400:300:r,4:1000:400:w-3": a left click (r: right,
        // wN: the wheel N notches) at those seconds, at canvas coordinates.
        struct Click {
            double t = 0;
            float x = 0, y = 0;
            int button = 0;  // 0 left, 1 right, -1 the wheel
            float wheel = 0;
        };
        std::vector<Click> clicks;
        size_t clickIndex = 0;
    } autoRun;

    // Runs the game with a fresh App (Android can call main() again in the
    // same process after the game was closed).
    static int start(int argc, char** argv);
    int run(int argc, char** argv);
    void change(std::unique_ptr<State> next);
    void startMenuMusic();
    void stopMenuMusic();
    bool menuMusicPlaying() const { return menuMusic_; }
    double menuBeat();
    double menuBpm() const { return menuBpm_; }
    // PulseForge style (issue #36): the menu music of the player's PulseForge
    // copy - its assets/menu tracks - one after another in a random order;
    // God's Hand's own music when there is no copy. forgeFolder is where they
    // were found.
    std::vector<std::string> forgeTracks;
    std::string forgeFolder;
    // PulseForge's tracks fetched from its GitHub repository into the data
    // folder when no copy has them (issue #64; Options > Download PulseForge
    // music): started by chooseMenuMusic() in the PulseForge style.
    ForgeFetch forgeFetch;
    void findForgeMusic();
    void chooseMenuMusic();  // Psych's, PulseForge's or ours, as the style and the copies found say
    void applyVolumes();
    // The language Options > Language names (Auto: the device's), from assets/lang.
    void applyLanguage();
    float effectiveVolume() const { return settings.muted ? 0.0f : settings.masterVol; }
    void saveSettings();
    void toggleFullscreen();
    // Loads (or drops) the "Psych Engine" interface from settings: textures,
    // sounds and menu music. `psychReport` says what was found.
    void applyPsychUi();
    // The Psych interface's note colours: Note Colors', or Psych's own with
    // Enable note colors off (issue #53).
    void applyNotePalette();
    std::string psychReport;
    std::string psychFolderInUse;  // the folder chosen, or the one found automatically
    // During a song: the Psych interface takes what the song's own mod has
    // first (fonts, health bar, notes, ratings, sounds); {} goes back.
    void psychUiForSong(const std::vector<std::string>& modRoots);
    bool psychAutomatic = false;   // no folder chosen: the best copy found on disk

    // Rendering mode (render_mode.hpp): the song being played is recorded to a
    // video. While it records, the game's time moves one video frame per loop.
    VideoRenderer renderer;
    bool renderCli = false;  // --render: the rendering mode for this run
    bool wantsRender() const;
    bool startRender(const std::string& title, const std::string& diff);  // false (and a notice) if it cannot
    void stopRender();
    std::string renderLabel;  // where the song is ("1:23 / 3:05"), shown while recording
    // A line of text at the bottom of the screen for a few seconds (any screen).
    void notify(const std::string& text, double seconds = 6.0);
    // Auto-update (updater.hpp): a newer release, downloaded and staged at start.
    update::Updater updater;
    std::shared_ptr<PackCheck> packCheck = std::make_shared<PackCheck>();
    void startPackCheck();  // state_modpacks.cpp; nothing if one is running
    // UPDATE on the main menu: the game starts again once it has closed (the
    // new start installs the staged files).
    bool restartAfterQuit = false;
    std::vector<std::string> commandLine;  // as the game was started, for that restart
    // Options opened from a song's pause menu: leaving them plays it again.
    std::unique_ptr<PlayRequest> optionsReturn;
    // Deaths on the song played last (Psych's "Blueballed" in the pause menu).
    int blueballed = 0;
    std::string blueballedSong;
    // Where the FPS counter ended on the window last frame, in window pixels:
    // 0 when it is off, and while a song is recorded (the video has none).
    float fpsPanelBottom() const { return fpsPanelBottom_; }
    // The counter's box on the window last frame (window pixels; empty when it is off or recording).
    Rectangle fpsPanelRect() const { return fpsPanelRect_; }

private:
    void frame();
    void volumeKeys();       // - and = change the master volume, 0 mutes (as in Flixel)
    void drawVolumeTray();
    double volumeShownAt_ = -10;
    double perfSince_ = 0;
    double renderClock_ = 0, renderStartReal_ = 0, lastSwap_ = 0;
    double renderT0_ = -1;  // the game clock when the recording started (-1: none yet)
    bool renderTried_ = false;
    bool screenProbed_ = false;  // iOS: what one frame drew, read back once (the CI's simulator check)
    FramePacer pacer_;           // Options > GRAPHICS > Low latency
    double frameStart_ = 0;      // when this frame started (real time)
    int pacerMonitor_ = -1;      // the monitor the pacer measured
    double pacerCheckAt_ = 0;
    std::vector<float> renderAudio_;
    std::string ffmpegPath_;
    bool ffmpegProbed_ = false;
    std::string notice_;
    double noticeUntil_ = 0;
    void drawRenderBadge();
    void backgroundNotices();  // what the updater and the mod pack check found, said once
    void autoPress();          // --press
    // Options > Motion blur: frames drawn into mbFrame_ and blended into
    // mbAccum_ (songs); while recording, the subframes of a video frame
    // averaged there.
    int renderSubframes() const;
    bool blurTargets(int w, int h);
    RenderTexture2D mbFrame_{}, mbAccum_{};
    bool mbPrimed_ = false;
    int subframe_ = 0;
    bool packNoticePending_ = false;  // the check at start: what it finds is said once
    update::Stage noticedStage_ = update::Stage::Idle;
    double backgroundAt_ = 0;
    std::string startNotice_;
    // The FPS counter and what Options adds under it (memory, frame times,
    // processor use, hardware), sampled twice a second.
    void drawFpsPanel();
    double statsAt_ = -10, cpuAt_ = 0, cpuSecs_ = 0;
    float fpsPanelW_ = 0, fpsPanelH_ = 0;  // the FPS panel's size (it fits its lines)
    float fpsPanelBottom_ = 0;             // fpsPanelBottom()
    Rectangle fpsPanelRect_{};             // fpsPanelRect()
    RenderTexture2D fpsPanelRt_{};         // the panel's picture, drawn ten times a second
    double fpsPanelAt_ = -10;
    float fpsPanelScale_ = 0;
    int fpsPanelFlags_ = -1;
    double presenceAt_ = -10;  // the last Discord status update
    std::string presenceId_;   // the Discord application it shows as ("": off)
    void refreshFpsPanel();
    float cpuUse_ = 0;
    unsigned long long memNow_ = 0, memPeak_ = 0, sysUsed_ = 0;
    double gpuBusy_ = -1;  // the graphics card's use (-1: the system does not say)
    bool gpuReady_ = false;
    unsigned long long vramUsed_ = 0, vramTotal_ = 0, vramFree_ = 0;
    std::array<float, 240> frameHist_{};  // the last frames' times (ms), for the graph
    size_t frameHistPos_ = 0;
    int perfFrames_ = 0;
    float perfUpd_ = 0, perfDraw_ = 0, perfWorst_ = 0;
    std::unique_ptr<State> state_, next_;
    float fade_ = 0;
    int fadeDir_ = 0;
    bool menuMusic_ = false;
    double menuBpm_ = 100, menuLoop_ = 0;
    PcmPtr menuPcm_;
    std::future<PcmPtr> menuJob_;
    bool psychMenuMusic_ = false;  // menuPcm_ is Psych's freakyMenu
    bool forgeMusic_ = false;      // menuPcm_ is a track of the PulseForge copy's (PulseForge style)
    size_t forgeLast_ = ~size_t(0);
    std::string forgeNow_;         // the track playing (its place in forgeTracks moves as fetched ones come in)
    int forgeFetchSeen_ = 0;       // forgeFetch's tracks already looked at
    bool forgeFetchDone_ = false;  // its end logged
    bool nextForgeTrack();         // the next one, at random (never the one just played)
    size_t shotIndex_ = 0;
    int winW_ = 1280, winH_ = 720;
    int shownW_ = 0, shownH_ = 0;  // window size last frame (logged on Android when it changes)
};

App& app();

// State factories
std::unique_ptr<State> makeTitle();
std::unique_ptr<State> makeMainMenu();
std::unique_ptr<State> makeStory();
std::unique_ptr<State> makeFreeplay();
std::unique_ptr<State> makeOptions();
std::unique_ptr<State> makeCredits();
std::unique_ptr<State> makeCalibration();
std::unique_ptr<State> makeNoteColors();  // Options: Psych's Note Colors
std::unique_ptr<State> makeNoteSkins();   // Options: Psych's Note Skins, with the notes on show
std::unique_ptr<State> makeKeyBindings();  // Options: the keys of 1 to 18 key charts
std::unique_ptr<State> makePlay(const PlayRequest& req);
std::unique_ptr<State> makeResults(const ResultData& r);
std::unique_ptr<State> makeChartEditor(const std::string& songId, const std::string& diff);
std::unique_ptr<State> makeModPacks();
std::unique_ptr<State> makeJsonMerge();  // Main menu: JSON MERGING (Options turns it on)
// AUTOCHART: the song list, then this screen for the song picked (issue #36).
std::unique_ptr<State> makeAutoChartStudio(const std::string& songId, int difficulty);
// SNIFF: the song list, then this screen for the song picked - its FL Studio
// projects and MIDI files made into its chart as SNIFF would (sniff.hpp).
std::unique_ptr<State> makeSniffStudio(const std::string& songId, const std::string& difficulty);
// Main menu: 7. The editors (state_editors.cpp), as Psych's Master Editor Menu.
std::unique_ptr<State> makeEditorMenu();
std::unique_ptr<State> makeCharacterEditor();
std::unique_ptr<State> makeStageEditor();
std::unique_ptr<State> makeEventEditor();
std::unique_ptr<State> makeScriptEditor();
std::unique_ptr<State> makeChartConverter();

// Waits (bounded) for detached preview/compose jobs before shutdown.
void waitForBackgroundJobs();

// Shared menu visuals
void drawMenuBackground(double now, unsigned tintHex, float pulse);
float menuPulse();  // 1 on each menu-music beat, decaying

}  // namespace gh
