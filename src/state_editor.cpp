// God's Hand of Principality and Demise. Copyright (c) 2026 deatuamae67-crypto.
// All rights reserved; see LICENSE. Forking is not allowed: contribute through issues.

// Chart editor (Freeplay: 7). A Psych / JS Engine style grid: an event lane,
// the opponent's lanes, then the player's, time flowing down past a fixed
// line; tabs on the right edit the song, the section under the line, the
// selected notes, the events and playback. Saves legacy/Psych 0.x JSON that
// this game, Psych Engine and JS Engine all read.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <random>
#include <unordered_map>

#include "app.hpp"
#include "autochart.hpp"
#include "audio_decode.hpp"
#include "bigit_chart.hpp"
#include "chart_binary.hpp"
#include "chart_stream.hpp"
#include "chart_tools.hpp"
#include "count_charts.hpp"
#include "flp_import.hpp"
#include "common.hpp"
#include "editor_save.hpp"
#include "sha256.hpp"
#include "editor_ui.hpp"
#include "keys.hpp"
#include "gfx.hpp"
#include "i18n.hpp"
#include "json.hpp"
#include "psych.hpp"
#include "raylib.h"
#include "scene.hpp"
#include "song_scan.hpp"
#include "state_play.hpp"
#include "state_ghx_editor.hpp"
#include "ghx_chart.hpp"
#include "ghx_authored.hpp"
#include "ghx_psych_policy.hpp"
#ifdef GH_ENABLE_GHX
#include "ghx_editor.hpp"
#endif

#ifndef GH_VERSION
#define GH_VERSION "dev"  // set by CMake from project(VERSION)
#endif

namespace gh {

namespace {
namespace fs = std::filesystem;
using gfx::Align;
using gfx::FontId;
using namespace edui;

fs::path toPath(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
std::string pathStr(const fs::path& p) {
    auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

const char* kBaseNoteTypes[] = {"", "Alt Animation", "Hurt Note", "GF Sing", "No Animation", "Hey!"};
const int kSnaps[] = {4, 8, 12, 16, 24, 32, 48, 64, 96, 192};
const std::string kNoType;

// Song tab, "Save as": what a save writes (issue #22); a count chart (.ghn,
// issue #36) holds each stack as one note with its count.
// "Compressed JSON" is JS Engine's "Save Compressed": the same JSON with no
// spaces or line breaks (Json.stringify without indent), any engine reads it.
enum SaveFormat { kSaveJson = 0, kSaveGhc = 1, kSaveBoth = 2, kSaveGhn = 3, kSaveJsonCompressed = 4, kSaveGhx = 5 };
// A JSON writes every note out as text (about 30 bytes each) and is built in
// memory: more than this many notes are saved as .ghc, .ghb or .ghn, which
// hold any number of them.
constexpr uint64_t kMaxJsonNotes = uint64_t(1) << 31;

// JSON with the spaces and line breaks between its tokens taken out (strings kept as they are).
std::string minifyJson(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    bool str = false, esc = false;
    for (char c : in) {
        if (str) {
            out += c;
            if (esc) esc = false;
            else if (c == '\\') esc = true;
            else if (c == '"') str = false;
        } else if (c == '"') {
            str = true;
            out += c;
        } else if (c != ' ' && c != '\n' && c != '\r' && c != '\t') {
            out += c;
        }
    }
    return out;
}
// Built-in events (Psych Engine and JS Engine), with what their values do.
struct EventInfo {
    const char* name;
    const char* help;
};
const EventInfo kEvents[] = {
    {"Hey!", "Value 1: BF, GF or empty for both. Value 2: seconds (default 0.6)."},
    {"Set GF Speed", "Value 1: beats per head bop (1 normal, 2 half speed...)."},
    {"Add Camera Zoom", "Value 1: game zoom to add (0.015). Value 2: HUD zoom to add (0.03)."},
    {"Set Camera Zoom", "Value 1: new default zoom ('default' or empty: the stage's)."},
    {"Tween Camera Zoom", "Value 1: zoom ('default' or empty: the stage's). Value 2: 'seconds, ease'."},
    {"Camera Bopping", "Value 1: beats between bops (4). Value 2: strength (1)."},
    {"Enable Camera Bop", "The camera bops on beats from here on."},
    {"Disable Camera Bop", "The camera stops bopping and returns to its zoom."},
    {"Camera Twist", "Value 1: strength. Value 2: 0 stops the twist, anything else starts it."},
    {"Camera Follow Pos", "Value 1: X, Value 2: Y. Both empty: back to following the singer."},
    {"Screen Shake", "Values 1 (camera) and 2 (HUD): 'seconds, strength', e.g. '1, 0.05'."},
    {"Play Animation", "Value 1: animation. Value 2: BF, GF or Dad (default Dad)."},
    {"Alt Idle Animation", "Value 1: BF, GF or Dad. Value 2: idle suffix, e.g. -alt."},
    {"Change Character", "Value 1: BF, GF or Dad. Value 2: the new character's name."},
    {"Change Scroll Speed", "Value 1: speed multiplier (1). Value 2: seconds to get there."},
    {"Change Note Multiplier", "Value 1: notes counted per hit. Value 2: 1 opponent, 2 player, empty both."},
    {"Fake Song Length", "Value 1: seconds shown on the time bar (empty: the real length). Value 2: 'true' to tween."},
    {"Change Song Name", "Value 1: name on the time bar (empty: the real one)."},
    {"Credits Popup", "Value 1: title (empty: the song). Value 2: composer(s)."},
    {"Popup", "Value 1: title. Value 2: message. The song waits until it is closed."},
    {"Popup (No Pause)", "Value 1: title. Value 2: message. The song keeps going."},
    {"Windows Notification", "Value 1: title. Value 2: message (shown in the game)."},
    {"Rainbow Eyesore", "Flashing colours until a step. Value 1: last step. Value 2: speed."},
    {"Enable Bot Energy", "The player can hold CTRL (BOT on touch) to let the bot play while energy lasts."},
    {"Disable Bot Energy", "Turns bot energy off."},
    {"Set Bot Energy Speeds", "Value 1: drain speed (1). Value 2: refill speed (1)."},
    {"Set Property", "Value 1: property (e.g. camGame.alpha). Value 2: new value."},
    {"Play Sound", "Value 1: sound file. Value 2: volume (1)."},
    {"Philly Glow", "Week 3 only. Value 1: 0 off, 1 on, 2 new colour."},
    {"Kill Henchmen", "Week 4 only."},
    {"BG Freaks Expression", "Week 6 (school stage) only."},
    {"Trigger BG Ghouls", "Week 6 (evil school stage) only."},
    {"Dadbattle Spotlight", "Week 1 only. Value 1: 0/1 off/on, 2 Dad, 3 BF."},
};

// The editor's values have no top (issue #36: spam, scroll speed, BPM...): only
// what keeps them a number the chart can hold.
constexpr double kNoTop = 1e15;

bool writeWav(const std::string& path, const Pcm& p) { return writeWavFile(path, p); }



// Immediate-mode widgets for the side panel (canvas coordinates).

}  // namespace

class ChartEditorState : public State {
public:
    void presence(discord::Activity& a) const override {
        a.details = "Charting";
        a.state = title_.empty() ? std::string() : title_ + (diff_.empty() ? "" : " [" + diff_ + "]");
    }
    ChartEditorState(std::string songId, std::string diff) : songId_(std::move(songId)), diff_(std::move(diff)) {
        const Settings& s = app().settings;
        previewMode_ = s.editorPreview;
        previewDown_ = s.editorPreviewDown;
        previewRect_ = {s.editorPreviewBox[0], s.editorPreviewBox[1], s.editorPreviewBox[2], s.editorPreviewBox[3]};
        clampPreview();
        loadEditorSettings();
    }
    ~ChartEditorState() override {
#ifdef GH_ENABLE_GHX
        if(ghxExport_.valid()){
            ghxProgress_->cancel=true;
            ghxExport_.wait();
        }
#endif
        full_.reset();
        for (Buddy& b : buddies_) {
            if (b.job.valid()) {
                Image img = b.job.get();
                if (img.data) UnloadImage(img);
            }
            if (b.tex.id && IsWindowReady()) UnloadTexture(b.tex);
        }
        if (fullRt_.id && IsWindowReady()) UnloadRenderTexture(fullRt_);
    }

    void enter() override {
        App& a = app();
        a.stopMenuMusic();
        a.mixer.stop();
        entry_ = a.library.find(songId_);
        if (!entry_) {
            error_ = "song not found";
            return;
        }
        const SongEntry copy = *entry_;
        const std::string d = diff_;
        job_ = std::async(std::launch::async, [copy, d] {
            // Freeplay offers 7 for audio without a chart. Gameplay needs
            // notes already present, whereas the editor starts with a grid.
            if (copy.autoChart && !kAutoChartOpen) {
                for (size_t i = 0; i < copy.diffs.size(); ++i) {
                    if (copy.diffs[i] != d || (i < copy.chartPaths.size() && !copy.chartPaths[i].empty())) continue;
                    auto blank = app().library.reloadAudio(copy);
                    if (blank.ok) {
                        blank.chart.title = copy.title;
                        blank.chart.difficulty = d;
                        blank.chart.finalize(120);
                    }
                    return blank;
                }
            }
            return app().library.prepare(copy, d, false);
        });
    }

    bool wantsMenuMusic() const override { return false; }
    // - and = change the playback speed here; every key while typing.
    bool keyReserved(int key) const override {
        return typing_ || key == KEY_MINUS || key == KEY_EQUAL || ((view_ & kViewVortex) && key >= KEY_ZERO && key <= KEY_NINE);
    }
    TouchLayout touchLayout() const override {
        TouchLayout t;
        t.pad = false;
#ifdef GH_ENABLE_GHX
        if(ghxExport_.valid()){t.keys={{"STOP",KEY_ESCAPE}};return t;}
#endif
        if (loaded_ && error_.empty())
            t.keys = {{"PLAY", KEY_SPACE}, {"SAVE", KEY_F2}, {"UNDO", KEY_F3}, {"BACK", KEY_ESCAPE}};
        return t;
    }

    void update(double dt) override {
        App& a = app();
        Input& in = a.input;
#ifdef GH_ENABLE_GHX
        if(ghxExport_.valid()){
            if(ghxExport_.wait_for(std::chrono::seconds(0))!=std::future_status::ready){
                if(in.back())ghxProgress_->cancel=true;
                return;
            }
            try{flash(ghxExport_.get());}
            catch(const std::exception& ex){flash(std::string("GHX export: ")+ex.what());}
            ghxProgress_.reset();
            if(!a.autoRun.editorExport.empty()){
                std::printf("[editor] %s\n",flash_.c_str());
                a.quit=true;
            }
            return;
        }
#endif
        if (job_.valid() && audioOnly_) {  // Reload audio: the editor goes on meanwhile
            if (job_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                Prepared p = job_.get();
                audioOnly_ = false;
                if (p.ok) {
                    inst_ = p.inst;
                    voiceP_ = p.voiceP;
                    voiceO_ = p.voiceO;
                    a.mixer.setTracks(inst_, voiceP_, voiceO_);
                    applyVolumes();
                    flash("Audio reloaded");
                } else {
                    flash("Audio: " + p.error);
                }
            }
        } else if (job_.valid()) {
            if (job_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
            Prepared p = job_.get();
            if (!p.ok) error_ = p.error.empty() ? "cannot load the chart" : p.error;
            else load(p);
        }
        if (!error_.empty() || !loaded_) {
            if (in.back() || in.accept()) a.change(makeFreeplay());
            if (!error_.empty() && (!a.autoRun.editorExport.empty() || a.autoRun.editorSave)) {
                std::fprintf(stderr, "%s\n", error_.c_str());
                a.quit = true;
            }
            return;
        }
        if (a.autoRun.editorSave && a.autoRun.editorExport.empty()) {
            if (a.autoRun.editorSaveGhx) saveFormat_ = kSaveGhx;
            save(false);
            std::printf("%s\n",flash_.c_str());
            a.quit=true;
            return;
        }
        if (!a.autoRun.editorExport.empty()) {  // testing: write the chart and quit
            if(hasGhxExtension(a.autoRun.editorExport)){
#ifdef GH_ENABLE_GHX
                exportGhxCopy(toPath(a.autoRun.editorExport));
                if(ghxExport_.valid())return;
                std::fprintf(stderr,"[editor] %s\n",flash_.c_str());
#else
                std::fprintf(stderr,"GHX support is disabled in this build\n");
#endif
                a.quit=true;
                return;
            }
            Count listed;
            for (const EdNote& n : notes_) addStackTo(n, listed);
            if (listed > Count(kMaxJsonNotes)) std::fprintf(stderr, "%s notes: more than a JSON is written with\n", listed.shown().c_str());
            else std::ofstream(toPath(a.autoRun.editorExport), std::ios::binary) << buildJson(eventsInChart());
            a.quit = true;
            return;
        }
        // SNIFF in the editor: FL Studio projects or scores dropped on the
        // window - several at once (a chart split over 1.flp, 2.flp, ...) make one chart.
        if (IsFileDropped()) {
            FilePathList dropped = LoadDroppedFiles();
            std::vector<std::string> fl;
            for (unsigned i = 0; i < dropped.count; ++i) {
                const std::string f = dropped.paths[i];
                if (isSniffFile(f)) fl.push_back(f);
            }
            UnloadDroppedFiles(dropped);
            if (!fl.empty()) importFlpFiles(fl);
        }
        if (flpPicking_) {  // a phone's file manager, answering
            int count = 0;
            const platform::Import st = platform::importStatus(&count);
            if (st == platform::Import::Done || st == platform::Import::Nothing) {
                flpPicking_ = false;
                platform::resetImport();
                if (st == platform::Import::Done) pendingFlp_ = platform::pickedFiles();
            }
        }
        if (!pendingFlp_.empty()) {  // chosen in the system's file picker
            std::vector<std::string> files;
            files.swap(pendingFlp_);
            if (pickKind_ == kPickChart) {
                openChartFile(files.front());
            } else if (pickKind_ == kPickEvents) {
                openEventsFile(files.front());
            } else {
                std::vector<std::string> fl;
                for (const std::string& f : files)
                    if (isSniffFile(f)) fl.push_back(f);
                if (!fl.empty()) importFlpFiles(fl);
            }
        }
        ui_.in = &in;
        ui_.mouse = gfx::toCanvas(GetMousePosition());
        ui_.click = in.mousePressed(MOUSE_BUTTON_LEFT) && !(a.touchMode && a.touch.covers(GetMousePosition()));
        ui_.rclick = in.mousePressed(MOUSE_BUTTON_RIGHT);
        ui_.wheel = in.wheel();
        ui_.used = false;
        typing_ = !ui_.focus.empty();
        const bool ctrl = in.isDown(KEY_LEFT_CONTROL) || in.isDown(KEY_RIGHT_CONTROL);
        const bool shift = in.isDown(KEY_LEFT_SHIFT) || in.isDown(KEY_RIGHT_SHIFT);

        // Playback
        if (playing_) {
            const double t = a.mixer.time(a.now) * 1000.0 + songOffset();  // Psych 1.0: the chart's time is the audio's plus the offset
            tickSounds(lastT_, t);
            buddiesSing(lastT_, t);
            lastT_ = t;
            cur_ = t;
            if (a.mixer.ended() || cur_ > songLength() + 2000) stopPlay();
        }
        updateFullPreview(dt);
        autosaveTick();
        if (typing_) {
            if (in.pressed(KEY_ESCAPE)) ui_.focus.clear();
            return;  // keys go to the text field (the panel still runs in draw)
        }
        if (in.pressed(KEY_SPACE)) togglePlay();
        if (in.pressed(KEY_F1)) help_ = !help_;
        if (in.pressed(KEY_F6)) setAdvanced(!advanced_);
        if (advanced_) {  // the advanced editor's own keys (issue #87)
            updateAdvanced(in, ctrl, shift);
            return;
        }
        // Psych's Vortex editor: 1 to 0 put a note in lanes 1 to 10 at the line (or take it away).
        if (view_ & kViewVortex) {
            static const int digits[10] = {KEY_ONE, KEY_TWO, KEY_THREE, KEY_FOUR, KEY_FIVE, KEY_SIX, KEY_SEVEN, KEY_EIGHT, KEY_NINE, KEY_ZERO};
            for (int k = 0; k < 10 && k < 2 * keys_; ++k)
                if (in.pressed(digits[k])) vortexToggle(k);
        }

        // Navigation (the wheel scrolls the grid unless it is over the panel;
        // with CTRL, a chart too wide for the screen sideways)
        const bool overPanel = ui_.mouse.x >= kPanelX - 10;
        float wheel = overPanel ? 0.0f : in.wheel();
        if (wheel != 0 && ctrl && wideGrid()) {
            scrollColumns(-wheel * 4.0f);
            wheel = 0;
        }
        {
            const Rectangle bar = laneBar();
            const bool onBar = wideGrid() && ui_.mouse.y >= bar.y - 6 && ui_.mouse.y <= bar.y + bar.height + 4 &&
                               ui_.mouse.x >= bar.x && ui_.mouse.x <= bar.x + bar.width;
            if (onBar && ui_.click) {
                laneDrag_ = true;
                ui_.click = false;
            }
            if (laneDrag_ && !IsMouseButtonDown(MOUSE_BUTTON_LEFT)) laneDrag_ = false;
            if (laneDrag_) {
                const float total = float(2 * keys_), shown = (viewR() - viewL()) / laneW();
                colScroll_ = (ui_.mouse.x - bar.x) / bar.width * total - shown * 0.5f;
            }
            scrollColumns(0);  // keeps it in range (the key count may have changed)
        }
        if (wheel != 0 || in.pressed(KEY_UP) || in.pressed(KEY_DOWN) || in.pressed(KEY_W) || in.pressed(KEY_S)) {
            if (wheel != 0 && freeScroll_) {  // Charting tab: the wheel moves smoothly, off the snap
                if (playing_) stopPlay();
                cur_ = std::max(0.0, cur_ - wheel * 48.0 / pxPerMs() * (shift ? 4 : 1));
            } else if (!(ctrl && in.pressed(KEY_S))) {
                int steps = wheel != 0 ? -int(std::round(wheel)) : (in.pressed(KEY_UP) || in.pressed(KEY_W) ? -1 : 1);
                if (shift) steps *= 4;
                stepBy(steps);
            }
        }
        // A touchscreen's UP / DOWN held: on, a step at a time (issue #61).
        if (holdDir_ != 0) {
            if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT)) holdDir_ = 0;
            else if (a.now >= holdNext_) {
                stepBy(holdDir_);
                holdNext_ = a.now + 0.07;
            }
        }
        const int jump = shift ? 4 : 1;  // SHIFT: four sections at a time
        if (in.pressed(KEY_A) && !ctrl) gotoSection(std::max(0, sectionAt(cur_) - jump));
        if (in.pressed(KEY_D) || in.pressed(KEY_PAGE_DOWN)) gotoSection(sectionAt(cur_) + jump);
        if (in.pressed(KEY_PAGE_UP)) gotoSection(sectionAt(cur_) - 1);
        if (in.pressed(KEY_HOME)) cur_ = 0;
        if (in.pressed(KEY_END)) cur_ = songLength();
        if (in.pressed(KEY_LEFT)) snapIdx_ = std::max(0, snapIdx_ - 1);
        if (in.pressed(KEY_RIGHT)) snapIdx_ = std::min(int(std::size(kSnaps)) - 1, snapIdx_ + 1);
        if (in.pressed(KEY_Z) && !ctrl) zoom_ = std::max(0.25f, zoom_ / 1.25f);
        if (in.pressed(KEY_X)) zoom_ = std::min(8.0f, zoom_ * 1.25f);

        // Editing
        if ((ctrl && in.pressed(KEY_Z)) || in.pressed(KEY_F3)) undo();
        if (ctrl && in.pressed(KEY_Y)) redo();
        if ((ctrl && in.pressed(KEY_S)) || in.pressed(KEY_F2)) save(false);
        if (ctrl && in.pressed(KEY_A)) selectSection();
        if (in.pressed(KEY_TAB)) {
            snapshot();
            EdSection& s = section(sectionAt(cur_));
            s.mustHit = !s.mustHit;
            dirty_ = statsDirty_ = true;
        }
        if (in.pressed(KEY_T)) {
            typeIdx_ = (typeIdx_ + 1) % int(noteTypes_.size());
            applyToSelection([&](EdNote& n) { n.type = typeId(noteTypes_[size_t(typeIdx_)]); });
        }
        if (in.pressed(KEY_Q) || in.pressed(KEY_E)) {
            const bool longer = in.pressed(KEY_E);
            applyToSelection([&](EdNote& n) {
                const double stepMs = 60000.0 / bpmAt(n.t) * snapBeats();
                n.len = std::max(0.0, n.len + (longer ? stepMs : -stepMs));
            });
        }
        if (in.pressed(KEY_LEFT_BRACKET) || in.pressed(KEY_RIGHT_BRACKET)) {
            double nb = section(sectionAt(cur_)).bpm + (in.pressed(KEY_RIGHT_BRACKET) ? 1 : -1) * (shift ? 0.1 : 1.0);
            setSectionBpm(sectionAt(cur_), nb);
        }
        if (in.pressed(KEY_MINUS)) { speed_ = std::max(0.1, std::round((speed_ - 0.1) * 10) / 10); dirty_ = statsDirty_ = true; edited(); }
        if (in.pressed(KEY_EQUAL)) { speed_ = std::min(10.0, std::round((speed_ + 0.1) * 10) / 10); dirty_ = statsDirty_ = true; edited(); }
        if (ctrl && in.pressed(KEY_C)) copySelectionOrSection();
        if (ctrl && in.pressed(KEY_X)) cutSelectionOrSection();
        if (ctrl && in.pressed(KEY_V)) paste();
        if (in.pressed(KEY_M)) mirror();
        if (in.pressed(KEY_DELETE)) {
            if (anySelected()) deleteSelection();
            else clearSection(true, false);
        }
        if (in.pressed(KEY_ENTER) || in.pressed(KEY_KP_ENTER)) {
            if (save(true)) return;
        }
        if (in.back() && !in.pressed(KEY_BACKSPACE) && ui_.dropId.empty()) {  // ESC closes an open list first
            if (help_) {
                help_ = false;
            } else if (advanced_) {
                setAdvanced(false);
            } else if (dirty_ && !noWarn_ && a.now - escAt_ > 2.0) {
                escAt_ = a.now;
                flash("Unsaved changes: ESC again to leave, Ctrl+S to save");
            } else {
                stopPlay();
                a.change(makeFreeplay());
                return;
            }
        }
    }

    void draw() override {
        App& a = app();
        gfx::beginCanvas();
        const Color bg = loaded_ ? theme().bg : Color{14, 10, 22, 255};
        ClearBackground(bg);
        DrawRectangleRec({0, 0, gfx::W, gfx::H}, bg);
#ifdef GH_ENABLE_GHX
        if(ghxExport_.valid()){
            gfx::text(FontId::Ui,ghxProgressText(*ghxProgress_),gfx::W/2,gfx::H/2-24,28,WHITE,Align::Center);
            gfx::text(FontId::Ui,"Exporting GHX copy    ESC to cancel",gfx::W/2,gfx::H/2+24,22,WHITE,Align::Center);
            gfx::endCanvas();
            return;
        }
#endif
        if (!error_.empty()) {
            gfx::text(FontId::Ui, "Chart editor: " + error_, gfx::W / 2, gfx::H / 2 - 20, 28, gfx::rgb(0xFF8080), Align::Center);
            gfx::text(FontId::Ui, app().touchMode ? "BACK to leave" : "ESC back", gfx::W / 2, gfx::H / 2 + 24, 22,
                      gfx::fade(WHITE, 0.6f), Align::Center);
            gfx::endCanvas();
            return;
        }
        if (!loaded_) {
            gfx::text(FontId::Ui, "Loading chart...", gfx::W / 2, gfx::H / 2 - 14, 28, WHITE, Align::Center);
            gfx::endCanvas();
            return;
        }
        if (advanced_) {
            drawAdvanced();
            gfx::endCanvas();
            return;
        }
        drawGrid();
        drawInfo();
        // The preview window takes the clicks on it (moving, resizing) from
        // the panel and the grid under it, and is drawn over them.
        const bool onPreview = previewMode_ != kPreviewOff && previewMouse();
        const bool click = ui_.click, rclick = ui_.rclick;
        const float wheel = ui_.wheel;
        if (onPreview || help_) {  // the help (F1) takes every click: one closes it
            ui_.click = ui_.rclick = false;
            ui_.wheel = 0;
        }
        if (help_) ui_.dropId.clear();  // the help covers the lists
        if (view_ & kViewNps) drawNpsGraph();
        if (view_ & kViewBuddies) drawBuddies();
        drawPanel();  // also handles the panel's clicks (immediate mode)
        drawMenus();
        if (previewMode_ != kPreviewOff) drawPreviewWindow();
        if (help_) {
            ui_.click = click;
            drawHelp();
        }
        ui_.overlays();  // the panel's and the menus' open lists, over everything
        if (!ui_.used && !typing_ && !onPreview) handleGridMouse();
        ui_.click = click;
        ui_.rclick = rclick;
        ui_.wheel = wheel;
        if (a.now - flashAt_ < 3.0)
            gfx::text(FontId::Ui, flash_, kGridCenter, gfx::H - 40, 24,
                      gfx::fade(gfx::rgb(0xFFE08A), float(std::min(1.0, 3.0 - (a.now - flashAt_)))), Align::Center, 1.5f);
        gfx::endCanvas();
    }

private:
    static constexpr float kPanelX = 880, kGridCenter = 555;
    struct UndoStep {
        std::vector<EdNote> notes;  // all of them, or those from a to b
        std::vector<EdSection> sections;
        std::vector<psych::ChartEvent> events;
        double speed = 1;
        bool full = true;
        double a = 0, b = 0;
        // The scripts' times and the events' lengths (issue #102): only these
        // of the song's other keys, which the Data tab changes on its own.
        std::string scriptTimes, eventLengths;
    };


    // --------------------------------------------------------- loading --
    // A chart's content into the editor (the song's, or one opened from a
    // file): its data, sections, notes and events; the audio stays.
    void adoptChart(const Chart& c, double audioMs) {
        keys_ = c.keys;
        speed_ = c.speed;
        title_ = c.title.empty() ? (entry_ ? entry_->title : title_) : c.title;
        player_ = c.player.empty() ? "bf" : c.player;
        opponent_ = c.opponent.empty() ? "dad" : c.opponent;
        gf_ = c.gf;
        stage_ = c.stage;
        songExtras_ = c.songExtras;  // the song's other keys (Psych 1.0, JS Engine...), written back as they came
        lenCache_.clear();
        syncScriptClips();
        sections_.clear();
        notes_.clear();
        events_.clear();
        selEvent_ = -1;
        const double endMs = std::max({c.lengthMs + 4000.0, audioMs, 8000.0});
        sections_ = edtools::sectionsOf(c, endMs);  // the chart's own, and those before them (issue #120)
        notes_.reserve(c.notes.size());
        std::vector<uint16_t> ids(c.noteTypes.size());
        for (size_t i = 0; i < ids.size(); ++i) ids[i] = typeId(c.noteTypes[i]);
        const uint16_t hurt = typeId("Hurt Note");
        bigStacks_.clear();
        bigLabels_.clear();
        compressedSpam_ = c.compressedSpam;
        for (const Note& n : c.notes) {
            EdNote e;
            e.t = n.time;
            e.col = uint16_t(n.side ? keys_ + n.lane : n.lane);
            e.len = n.length;
            e.type = n.type < ids.size() ? ids[n.type] : 0;
            if (e.type == 0 && n.kind == kMine) e.type = hurt;
            setStack(e, c.countOf(n));  // any number of notes (issue #36)
            notes_.push_back(e);
        }
        sortNotes();
        events_ = c.events;
        sortEvents();
        rebuildStarts();
        scanNames(c);
        statsDirty_ = true;
    }

    void load(const Prepared& p) {
        const Chart& c = p.chart;
#ifdef GH_GHX_PORTABLE_READER
        // Opening an arbitrary GHX through this editor could group or normalize existing records.
        if(c.preserveIndividualNotes){
            error_="Use the full GHX editor to edit an existing GHX. New GHX charts can be saved from the Song tab.";
            return;
        }
#endif
        inst_ = p.inst;
        voiceP_ = p.voiceP;
        voiceO_ = p.voiceO;
        needsVoices_ = voiceP_ || voiceO_;
        adoptChart(c, inst_ ? double(inst_->frames()) * 1000.0 / Mixer::kRate : 0.0);
        // A new grid loaded only audio. It must not replace an events file it never opened.
        const bool blank = entry_->autoChart && c.notes.empty() && !c.autoCharted;
        eventsFile_ = p.eventsPath;
        eventsHash_ = p.eventsHash;
        ambiguousEvents_ = p.ambiguousEvents;
        // Saved as it was found: a .ghc alone stays a .ghc (a chart of a
        // billion notes is not written out as JSON), a .ghc with its JSON
        // keeps both.
        saveFormat_ = kSaveJson;
        for (size_t i = 0; i < entry_->diffs.size() && i < entry_->chartPaths.size(); ++i)
            if (entry_->diffs[i] == diff_ && endsWithI(entry_->chartPaths[i], ".json")) {
                // A compressed JSON (JS Engine's "Save Compressed") stays compressed:
                // no line break in its first 64 KB.
                if (FILE* f = std::fopen(entry_->chartPaths[i].c_str(), "rb")) {
                    char buf[65536];
                    const size_t got = std::fread(buf, 1, sizeof buf, f);
                    std::fclose(f);
                    if (got > 64 && std::memchr(buf, '\n', got) == nullptr) saveFormat_ = kSaveJsonCompressed;
                }
            }
        for (size_t i = 0; i < entry_->diffs.size() && i < entry_->chartPaths.size(); ++i)
            if (entry_->diffs[i] == diff_ && endsWithI(entry_->chartPaths[i], kCountChartExt)) saveFormat_ = kSaveGhn;
        for (size_t i = 0; i < entry_->diffs.size() && i < entry_->chartPaths.size(); ++i)
            if (entry_->diffs[i] == diff_ && endsWithI(entry_->chartPaths[i], kBinaryChartExt)) {
                std::error_code ec;
                const std::string& g = entry_->chartPaths[i];
                saveFormat_ = fs::exists(toPath(g.substr(0, g.size() - std::strlen(kBinaryChartExt)) + ".json"), ec) ? kSaveBoth
                                                                                                                       : kSaveGhc;
            }
        // AutoChart's charts stay AutoChart's: saved as .ghac only (issue #36).
        autoCharted_ = c.autoCharted;
        if (autoCharted_) saveFormat_ = kSaveGhn;
        loaded_ = true;
        App& a = app();
        a.mixer.setTracks(inst_, voiceP_, voiceO_);
        a.mixer.setRate(1.0);
        if (entry_->builtin) flash("Built-in song: saving makes an editable copy in songs/");
        if (blank) flash("New chart: set BPM in Song and place notes on the grid");
        if (autoCharted_) flash("Made by AutoChart: it saves as .ghac only, which no other engine reads");
        else if (compressedSpam_) flash("Compressed spam (notes worth more than one): it saves as iutk .bin, its own format");
    }

    // Note types and events offered in the lists: the built-in ones, the
    // mod's custom_notetypes / custom_events, and whatever the chart uses.
    void scanNames(const Chart& c) {
        scene::Files files;
        std::vector<std::string> roots = entry_->assetRoots;
        if (roots.empty() && !entry_->modRoot.empty()) roots.push_back(entry_->modRoot);
        roots.push_back(app().base + "mods/");
        files.setRoots(roots);
        auto addUnique = [](std::vector<std::string>& v, const std::string& s) {
            if (std::find(v.begin(), v.end(), s) == v.end()) v.push_back(s);
        };
        auto stem = [](const std::string& path) {
            std::string n = pathStr(toPath(path).filename());
            const size_t dot = n.rfind('.');
            return dot == std::string::npos ? n : n.substr(0, dot);
        };
        for (const char* t : kBaseNoteTypes) addUnique(noteTypes_, t);
        for (const char* ext : {".lua", ".hx", ".txt"})
            for (const std::string& f : files.list("custom_notetypes", ext)) addUnique(noteTypes_, stem(f));
        for (const std::string& t : c.noteTypes) addUnique(noteTypes_, t);
        for (const EventInfo& e : kEvents) addUnique(eventNames_, e.name);
        for (const char* ext : {".lua", ".hx", ".txt"})
            for (const std::string& f : files.list("custom_events", ext)) {
                const std::string n = stem(f);
                addUnique(eventNames_, n);
                if (endsWithI(f, ".txt")) {
                    std::string text;
                    if (scene::readFile(f, text)) eventHelp_[n] = trim(text);
                }
            }
        for (const psych::ChartEvent& e : events_) addUnique(eventNames_, e.name);
        lenCache_.clear();  // the lengths their descriptions give
    }

    // ------------------------------------------------------------ timing --
    void rebuildStarts() {
        starts_.assign(sections_.size() + 1, 0.0);
        beatStarts_.assign(sections_.size() + 1, 0.0);
        for (size_t i = 0; i < sections_.size(); ++i) {
            starts_[i + 1] = starts_[i] + sections_[i].beats * 60000.0 / sections_[i].bpm;
            beatStarts_[i + 1] = beatStarts_[i] + sections_[i].beats;
        }
    }
    EdSection& section(int i) {
        i = std::max(0, i);
        if (int(sections_.size()) <= i) {
            while (int(sections_.size()) <= i) {
                EdSection s = sections_.empty() ? EdSection{} : sections_.back();
                s.altAnim = s.gf = false;
                s.extras.clear();
                sections_.push_back(s);
            }
            rebuildStarts();
        }
        return sections_[size_t(i)];
    }
    double lastBpm() const { return sections_.empty() ? 120 : sections_.back().bpm; }
    double lastBeats() const { return sections_.empty() ? 4 : sections_.back().beats; }
    int sectionAt(double ms) {
        if (starts_.size() != sections_.size() + 1) rebuildStarts();
        if (ms < 0) return 0;
        const auto it = std::upper_bound(starts_.begin(), starts_.end(), ms);
        int i = int(it - starts_.begin()) - 1;
        if (i >= int(sections_.size())) i = int(sections_.size()) + int((ms - starts_.back()) / (lastBeats() * 60000.0 / lastBpm()));
        return std::max(0, i);
    }
    double sectionStart(int i) {
        if (starts_.size() != sections_.size() + 1) rebuildStarts();
        if (i < int(starts_.size())) return starts_[size_t(std::max(0, i))];
        return starts_.back() + (i - int(sections_.size())) * lastBeats() * 60000.0 / lastBpm();
    }
    double sectionBeatStart(int i) {
        if (i < int(beatStarts_.size())) return beatStarts_[size_t(std::max(0, i))];
        return beatStarts_.back() + (i - int(sections_.size())) * lastBeats();
    }
    double bpmAt(double ms) {
        const int s = sectionAt(ms);
        return s < int(sections_.size()) ? sections_[size_t(s)].bpm : lastBpm();
    }
    double beatAt(double ms) {
        const int s = sectionAt(ms);
        return sectionBeatStart(s) + (ms - sectionStart(s)) * bpmAt(ms) / 60000.0;
    }
    double msAtBeat(double beat) {
        if (beat <= 0) return beat * 60000.0 / bpmAt(0);
        int s;
        if (beat < beatStarts_.back()) s = int(std::upper_bound(beatStarts_.begin(), beatStarts_.end(), beat) - beatStarts_.begin()) - 1;
        else s = int(sections_.size()) + int((beat - beatStarts_.back()) / lastBeats());
        const double bpm = s < int(sections_.size()) ? sections_[size_t(s)].bpm : lastBpm();
        return sectionStart(s) + (beat - sectionBeatStart(s)) * 60000.0 / bpm;
    }
    double snapBeats() const { return 4.0 / kSnaps[snapIdx_]; }
    double snapBeat(double b) const { return std::round(b / snapBeats()) * snapBeats(); }
    double songLength() {
        double l = inst_ ? double(inst_->frames()) * 1000.0 / Mixer::kRate : 0.0;
        if (!notes_.empty()) l = std::max(l, notes_.back().t + notes_.back().len);
        return l;
    }
    void gotoSection(int s) {
        if (playing_) stopPlay();
        cur_ = sectionStart(std::max(0, s));
    }
    // A section's tempo; the following sections that shared the old one follow.
    void setSectionBpm(int s, double bpm) {
        bpm = clampv(bpm, 0.01, kNoTop);
        snapshot();
        const double old = section(s).bpm;
        for (size_t i = size_t(s); i < sections_.size() && std::fabs(sections_[i].bpm - old) < 1e-9; ++i) sections_[i].bpm = bpm;
        rebuildStarts();
        dirty_ = statsDirty_ = true;
    }

    // ------------------------------------------------------------ editing --
    // Note types by number (EdNote::type); 0 is a normal note.
    uint16_t typeId(const std::string& name) {
        if (name.empty()) return 0;
        for (size_t i = 1; i < typeNames_.size(); ++i)
            if (typeNames_[i] == name) return uint16_t(i);
        if (typeNames_.size() >= 65535) return 0;
        typeNames_.push_back(name);
        typeHurt_.push_back(name.find("Hurt") != std::string::npos);
        return uint16_t(typeNames_.size() - 1);
    }

    // Notes from time a to b (both included), as iterators.
    std::pair<std::vector<EdNote>::iterator, std::vector<EdNote>::iterator> notesIn(double a, double b) {
        auto lo = std::lower_bound(notes_.begin(), notes_.end(), a, [](const EdNote& n, double v) { return n.t < v; });
        auto hi = std::upper_bound(lo, notes_.end(), b, [](double v, const EdNote& n) { return v < n.t; });
        return {lo, hi};
    }
    // One note into its place (time, then column): no sort of the whole chart.
    void insertNote(const EdNote& n) {
        auto at = std::upper_bound(notes_.begin(), notes_.end(), n,
                                   [](const EdNote& a, const EdNote& b) { return a.t != b.t ? a.t < b.t : a.col < b.col; });
        notes_.insert(at, n);
    }

    // Each column's hold trails as runs (issue #95): overlapping holds joined
    // into one, so a column full of holds draws one trail and only the runs
    // in view are looked at, however long the longest hold.
    std::vector<std::vector<std::pair<double, double>>> holdRuns_;
    // The runs of column `col` that reach into [from, to].
    template <class F>
    void forHoldRuns(int col, double from, double to, F f) const {
        if (col < 0 || size_t(col) >= holdRuns_.size()) return;
        const std::vector<std::pair<double, double>>& r = holdRuns_[size_t(col)];
        auto it = std::lower_bound(r.begin(), r.end(), from, [](const std::pair<double, double>& x, double v) { return x.second < v; });
        for (; it != r.end() && it->first <= to; ++it) f(it->first, it->second);
    }
    // What the info panel shows, counted again only after a change (a chart
    // of millions of notes is not walked every frame).
    struct Stats {
        Count total;
        int selected = 0;
        size_t firstSel = size_t(-1);  // index of the first selected note
        double maxLen = 0;
    };
    const Stats& stats() {
        if (notes_.size() != statsSize_ || statsDirty_) {
            Stats st;
            for (std::vector<std::pair<double, double>>& r : holdRuns_) r.clear();
            for (size_t i = 0; i < notes_.size(); ++i) {
                const EdNote& n = notes_[i];
                addStackTo(n, st.total);
                if (n.sel && st.selected++ == 0) st.firstSel = i;
                st.maxLen = std::max(st.maxLen, n.len);
                if (n.len > 0 && n.col < 2 * kMaxKeys) {  // notes_ go by time: each column's runs too
                    if (holdRuns_.size() <= n.col) holdRuns_.resize(size_t(n.col) + 1);
                    std::vector<std::pair<double, double>>& r = holdRuns_[n.col];
                    if (!r.empty() && n.t < r.back().second) r.back().second = std::max(r.back().second, n.t + n.len);
                    else r.push_back({n.t, n.t + n.len});
                }
            }
            stats_ = st;
            statsSize_ = notes_.size();
            statsDirty_ = false;
        }
        return stats_;
    }

    void sortNotes() {
        std::stable_sort(notes_.begin(), notes_.end(), [](const EdNote& a, const EdNote& b) {
            return a.t != b.t ? a.t < b.t : a.col < b.col;
        });
    }
    void sortEvents() {
        std::stable_sort(events_.begin(), events_.end(),
                         [](const psych::ChartEvent& a, const psych::ChartEvent& b) { return a.timeMs < b.timeMs; });
    }
    // Undo: a step keeps the whole chart, or only the notes from time a to
    // b for edits that touch nothing else (placing, removing, pasting...):
    // on a chart of millions of notes those are what keeps editing quick.
    void snapshot() { snapshotRange(-1e300, 1e300); }
    void snapshotRange(double a, double b) {
        edited();
        UndoStep st;
        st.sections = sections_;
        st.events = events_;
        st.speed = speed_;
        st.scriptTimes = rawExtra("ghScriptTimes");
        st.eventLengths = rawExtra("ghEventLengths");
        st.full = a <= -1e299 && b >= 1e299;
        st.a = a;
        st.b = b;
        if (st.full) {
            st.notes = notes_;
        } else {
            auto r = notesIn(a, b);
            st.notes.assign(r.first, r.second);
        }
        undo_.push_back(std::move(st));
        // At most the steps the Charting tab says (100), and not more notes kept than a few charts' worth.
        auto kept = [&] {
            size_t k = 0;
            for (const UndoStep& u : undo_) k += u.notes.size();
            return k;
        };
        const size_t budget = std::max<size_t>(size_t(1) << 22, notes_.size() * 3);
        while (undo_.size() > 1 && (undo_.size() > size_t(std::max(1.0, undoMax_)) || kept() > budget)) undo_.erase(undo_.begin());
        redo_.clear();
        statsDirty_ = true;
    }
    void restore(std::vector<UndoStep>& from, std::vector<UndoStep>& to, const char* what) {
        if (from.empty()) return;
        edited();
        UndoStep& st = from.back();
        UndoStep back;
        back.sections = sections_;
        back.events = events_;
        back.speed = speed_;
        back.scriptTimes = rawExtra("ghScriptTimes");
        back.eventLengths = rawExtra("ghEventLengths");
        back.full = st.full;
        back.a = st.a;
        back.b = st.b;
        if (st.full) {
            back.notes = std::move(notes_);
            notes_ = std::move(st.notes);
        } else {
            auto r = notesIn(st.a, st.b);
            back.notes.assign(r.first, r.second);
            const size_t at = size_t(r.first - notes_.begin());
            notes_.erase(r.first, r.second);
            notes_.insert(notes_.begin() + std::ptrdiff_t(at), st.notes.begin(), st.notes.end());
        }
        sections_ = std::move(st.sections);
        events_ = std::move(st.events);
        speed_ = st.speed;
        edtools::setExtraJson(songExtras_, "ghScriptTimes", st.scriptTimes);
        edtools::setExtraJson(songExtras_, "ghEventLengths", st.eventLengths);
        lenCache_.clear();
        syncScriptClips();
        from.pop_back();
        to.push_back(std::move(back));
        rebuildStarts();
        selEvent_ = -1;
        advSel_.clear();
        dirty_ = statsDirty_ = true;
        flash(what);
    }
    // A song key as its JSON text ("" when absent).
    std::string rawExtra(std::string_view key) const {
        for (const auto& [k, v] : songExtras_)
            if (k == key) return v;
        return {};
    }
    void undo() { restore(undo_, redo_, "Undo"); }
    void redo() { restore(redo_, undo_, "Redo"); }

    // The selection, from the counts stats() keeps (every change of the
    // selection marks them stale), so the panel does not walk the chart.
    bool anySelected() { return stats().selected > 0; }
    EdNote* firstSelected() {
        const Stats& st = stats();
        if (st.selected == 0) return nullptr;
        if (st.firstSel < notes_.size() && notes_[st.firstSel].sel) return &notes_[st.firstSel];
        for (EdNote& n : notes_)
            if (n.sel) return &n;
        return nullptr;
    }
    int selectedCount() { return stats().selected; }
    void clearSelection() {
        if (!statsDirty_ && stats().selected == 0) return;
        for (EdNote& n : notes_) n.sel = false;
        statsDirty_ = true;
    }
    template <class F>
    void applyToSelection(F f) {
        if (!anySelected()) return;
        snapshot();
        for (EdNote& n : notes_)
            if (n.sel) f(n);
        sortNotes();
        dirty_ = statsDirty_ = true;
        statsDirty_ = true;
    }
    void selectSection() {
        const int s = sectionAt(cur_);
        const double a = sectionStart(s), b = sectionStart(s + 1);
        clearSelection();
        int count = 0;
        for (auto r = notesIn(a - 0.5, b - 0.5); r.first != r.second; ++r.first)
            if (r.first->t < b - 0.5) {
                r.first->sel = true;
                ++count;
            }
        userSel_ = true;
        statsDirty_ = true;
        flash(TextFormat("%s notes selected", fmtCountLL(count).c_str()));
    }
    void deleteSelection() {
        double a = 1e300, b = -1e300;
        for (const EdNote& n : notes_)
            if (n.sel) {
                a = std::min(a, n.t);
                b = std::max(b, n.t);
            }
        if (a > b) return;
        snapshotRange(a, b);
        auto r = notesIn(a, b);
        notes_.erase(std::remove_if(r.first, r.second, [](const EdNote& n) { return n.sel; }), r.second);
        dirty_ = statsDirty_ = true;
    }

    // The note of column `col` nearest to t within tolMs (-1: none).
    long findNote(double t, int col, double tolMs) {
        auto lo = std::lower_bound(notes_.begin(), notes_.end(), t - tolMs, [](const EdNote& n, double v) { return n.t < v; });
        long best = -1;
        double bestD = 1e300;
        for (auto it = lo; it != notes_.end() && it->t <= t + tolMs; ++it)
            if (it->col == col && std::fabs(it->t - t) < bestD) {
                bestD = std::fabs(it->t - t);
                best = long(it - notes_.begin());
            }
        return best;
    }
    long findEvent(double t, double tolMs) {
        for (size_t i = 0; i < events_.size(); ++i)
            if (std::fabs(events_[i].timeMs - t) <= tolMs) return long(i);
        return -1;
    }

    // The clipboard holds beats from where the copy starts (JS Engine's), so
    // what is copied under one BPM pastes as the same rhythm under another.
    // clipWhole_: it holds whole sections, pasted at a section's start.
    void clipNote(const EdNote& n, double baseBeat) {
        EdNote c = n;
        const double b = beatAt(n.t);
        c.t = b - baseBeat;
        c.len = n.len > 0 ? beatAt(n.t + n.len) - b : 0;
        c.sel = false;
        clipboard_.push_back(c);
    }
    void clipEvent(const psych::ChartEvent& e, double baseBeat) {
        psych::ChartEvent c = e;
        c.timeMs = beatAt(e.timeMs) - baseBeat;
        clipEvents_.push_back(c);
    }
    // Copy (CTRL + C) takes the selection when it was made on purpose and
    // some of it is on screen; else the section under the line - a note just
    // placed, notes pasted earlier or a selection scrolled away do not stand
    // in for the section (issue #113).
    bool selectionToCopy() {
        if (!userSel_ || !anySelected()) return false;
        const double tTop = cur_ - (lineY() - 40) / pxPerMs() - laneW() / pxPerMs(), tBot = cur_ + (gfx::H - lineY()) / pxPerMs();
        for (auto r = notesIn(tTop, tBot); r.first != r.second; ++r.first)
            if (r.first->sel) return true;
        return false;
    }
    void copySelectionOrSection() {
        if (selectionToCopy()) copySelected();
        else copySection();
    }
    void copySelected() {
        const EdNote* first = firstSelected();
        if (!first) return;
        clipboard_.clear();
        clipEvents_.clear();
        const double b = beatAt(first->t), base = cells() ? cellBeat(b) : snapBeat(b);
        for (const EdNote& n : notes_)
            if (n.sel) clipNote(n, base);
        clipWhole_ = false;
        flash(clipboard_.size() == 1 ? std::string("Copied the selected note")
                                     : "Copied the " + fmtCountLL((long long)clipboard_.size()) + " selected notes");
    }
    // The section under the line: its notes and events (as the Section tab's
    // Notes / Events boxes say).
    void copySection() {
        clipboard_.clear();
        clipEvents_.clear();
        const int s = sectionAt(cur_);
        const double a = sectionStart(s), b = sectionStart(s + 1), base = beatAt(a);
        if (affectNotes_)
            for (auto r = notesIn(a - 0.5, b - 0.5); r.first != r.second; ++r.first)
                if (r.first->t < b - 0.5) clipNote(*r.first, base);
        if (affectEvents_)
            for (const psych::ChartEvent& e : events_)
                if (e.timeMs >= a - 0.5 && e.timeMs < b - 0.5) clipEvent(e, base);
        clipWhole_ = true;
        flash("Copied section " + std::to_string(s) + ": " + clipSummary());
    }
    std::string clipSummary() const {
        std::string r = fmtCountLL((long long)clipboard_.size()) + (clipboard_.size() == 1 ? " note" : " notes");
        if (!clipEvents_.empty()) r += ", " + fmtCountLL((long long)clipEvents_.size()) + (clipEvents_.size() == 1 ? " event" : " events");
        return r;
    }
    // JS Engine's copy of a range of sections: their notes and events go to
    // the clipboard, from the start of the first one; paste puts them at the
    // start of the section under the line.
    void copySectionRange(int from, int to) {
        if (from > to) std::swap(from, to);
        from = std::max(0, from);
        to = std::min(to, int(sections_.size()) - 1);
        if (to < from) return;
        clipboard_.clear();
        clipEvents_.clear();
        const double a = sectionStart(from), end = sectionStart(to + 1), base = beatAt(a);
        for (auto r = notesIn(a - 0.5, end - 0.5); affectNotes_ && r.first != r.second; ++r.first)
            if (r.first->t < end - 0.5) clipNote(*r.first, base);
        for (const psych::ChartEvent& e : events_)
            if (affectEvents_ && e.timeMs >= a - 0.5 && e.timeMs < end - 0.5) clipEvent(e, base);
        clipWhole_ = true;
        flash(TextFormat("Copied sections %d to %d: %s", from, to, clipSummary().c_str()));
    }

    void reloadAudio() {
        if (job_.valid() || !entry_) return;
        stopPlay();
        const SongEntry copy = *entry_;
        audioOnly_ = true;
        job_ = std::async(std::launch::async, [copy] { return app().library.reloadAudio(copy); });
        flash("Reloading the audio...");
    }
    // The chart as saved on disk (the editor starts again on it); with
    // unsaved changes, the second click.
    void reloadChart() {
        if (dirty_ && !reloadArmed_) {
            reloadArmed_ = true;
            flash("Unsaved changes: click again to reload the chart without them");
            return;
        }
        stopPlay();
        app().change(makeChartEditor(songId_, diff_));
    }

    // Cut: copy, then remove what was copied (the selection, or the section's notes and events).
    void cutSelectionOrSection() {
        if (selectionToCopy()) {
            copySelected();
            deleteSelection();
            flash("Cut " + clipSummary());
        } else {
            cutSection();
        }
    }
    void cutSection() {
        copySection();
        clearSection(affectNotes_, affectEvents_);
        flash("Cut section " + std::to_string(sectionAt(cur_)) + ": " + clipSummary());
    }
    // Paste (CTRL + V): sections at the start of the section under the line,
    // notes at the line (its cell).
    void paste() {
        const double b = beatAt(cur_);
        if (clipWhole_) pasteSection();
        else pasteAt(cells() ? cellBeat(b) : snapBeat(b), "at the line");
    }
    void pasteSection() {
        const int s = sectionAt(cur_);
        pasteAt(beatAt(sectionStart(s)), ("on section " + std::to_string(s)).c_str());
    }
    // The clipboard at beat `at`: the notes pasted are selected (DEL removes
    // them again); a note where one already is is not doubled, nor an event.
    void pasteAt(double at, const char* where) {
        if (clipboard_.empty() && clipEvents_.empty()) {
            flash("Nothing copied yet");
            return;
        }
        snapshot();
        clearSelection();
        userSel_ = false;
        const size_t n0 = notes_.size();
        auto taken = [&](double t, int col) {
            auto it = std::lower_bound(notes_.begin(), notes_.begin() + long(n0), t - 0.5, [](const EdNote& n, double v) { return n.t < v; });
            for (; it != notes_.begin() + long(n0) && it->t <= t + 0.5; ++it)
                if (it->col == col) return true;
            return false;
        };
        long long added = 0;
        for (EdNote c : clipboard_) {
            const double b = at + c.t;
            c.t = msAtBeat(b);
            c.len = c.len > 0 ? msAtBeat(b + c.len) - c.t : 0;
            c.sel = true;
            if (c.col >= 2 * keys_ || taken(c.t, c.col)) continue;
            notes_.push_back(c);
            ++added;
        }
        const size_t e0 = events_.size();
        for (psych::ChartEvent e : clipEvents_) {
            e.timeMs = msAtBeat(at + e.timeMs);
            bool dup = false;
            for (size_t i = 0; i < e0 && !dup; ++i)
                dup = std::fabs(events_[i].timeMs - e.timeMs) < 0.5 && events_[i].name == e.name && events_[i].v1 == e.v1 && events_[i].v2 == e.v2;
            if (!dup) events_.push_back(e);
        }
        sortNotes();
        sortEvents();
        dirty_ = statsDirty_ = true;
        std::string msg = "Pasted " + fmtCountLL(added) + (added == 1 ? " note" : " notes");
        if (events_.size() > e0) msg += ", " + fmtCountLL((long long)(events_.size() - e0)) + (events_.size() - e0 == 1 ? " event" : " events");
        flash(msg + " " + where);
    }
    void clearSection(bool notes, bool events) {
        snapshot();
        const int s = sectionAt(cur_);
        const double a = sectionStart(s), b = sectionStart(s + 1);
        if (notes)
            notes_.erase(std::remove_if(notes_.begin(), notes_.end(), [&](const EdNote& n) { return n.t >= a - 0.5 && n.t < b - 0.5; }),
                         notes_.end());
        if (events)
            events_.erase(std::remove_if(events_.begin(), events_.end(),
                                         [&](const psych::ChartEvent& e) { return e.timeMs >= a - 0.5 && e.timeMs < b - 0.5; }),
                          events_.end());
        selEvent_ = -1;
        dirty_ = statsDirty_ = true;
    }
    // Notes of the selection (or the section) change sides.
    void swapSides() {
        const bool sel = anySelected();
        snapshot();
        const int s = sectionAt(cur_);
        const double a = sectionStart(s), b = sectionStart(s + 1);
        for (EdNote& n : notes_)
            if (sel ? n.sel : (n.t >= a - 0.5 && n.t < b - 0.5)) n.col = n.col >= keys_ ? n.col - keys_ : n.col + keys_;
        sortNotes();
        dirty_ = statsDirty_ = true;
    }
    // Left becomes right within each side.
    void mirror() {
        const bool sel = anySelected();
        snapshot();
        const int s = sectionAt(cur_);
        const double a = sectionStart(s), b = sectionStart(s + 1);
        for (EdNote& n : notes_)
            if (sel ? n.sel : (n.t >= a - 0.5 && n.t < b - 0.5)) {
                const int side = n.col >= keys_ ? 1 : 0, lane = n.col % keys_;
                n.col = side * keys_ + (keys_ - 1 - lane);
            }
        sortNotes();
        dirty_ = statsDirty_ = true;
        flash("Mirrored");
    }
    // Copies the notes of the section `back` sections earlier into this one.
    void copyLastSection(int back) {
        const int s = sectionAt(cur_), from = s - back;
        if (from < 0) return;
        snapshot();
        const double fa = sectionStart(from), fb = sectionStart(from + 1), shift = beatAt(sectionStart(s)) - beatAt(fa);
        std::vector<EdNote> add;
        for (const EdNote& n : notes_)
            if (n.t >= fa - 0.5 && n.t < fb - 0.5) {  // in beats: the same rhythm under another BPM
                EdNote c = n;
                const double b = beatAt(n.t) + shift;
                c.t = msAtBeat(b);
                c.len = n.len > 0 ? msAtBeat(beatAt(n.t + n.len) + shift) - c.t : 0;
                c.sel = false;
                add.push_back(c);
            }
        for (const EdNote& c : add)
            if (findNote(c.t, c.col, 0.5) < 0) notes_.push_back(c);
        sortNotes();
        dirty_ = statsDirty_ = true;
        flash(TextFormat("Copied %d notes from section %d", int(add.size()), from));
    }
    // JS Engine style spam tools: a note on every snap of the section.
    void fillSection(int pattern, int side) {
        snapshot();
        const int s = sectionAt(cur_);
        const double b0 = sectionBeatStart(s), b1 = sectionBeatStart(s + 1);
        std::mt19937 r(unsigned(s * 7919 + snapIdx_));
        int k = 0;
        for (double b = b0; b < b1 - 1e-6; b += snapBeats(), ++k) {
            const double t = msAtBeat(b);
            int lane = 0;
            if (pattern == 0) lane = fillLane_ % keys_;                       // one lane
            else if (pattern == 1) lane = k % keys_;                          // stairs
            else if (pattern == 2) lane = (keys_ - 1) - (k % keys_);          // stairs down
            else if (pattern == 3) lane = int(r() % unsigned(keys_));         // random
            else lane = (k % 2) ? keys_ - 1 - (k / 2) % keys_ : (k / 2) % keys_;  // zigzag
            for (int sd = 0; sd < 2; ++sd) {
                if (side != 2 && side != sd) continue;
                const int col = sd * keys_ + lane;
                if (findNote(t, col, 0.5) >= 0) continue;
                EdNote n;
                n.t = t;
                n.col = col;
                n.type = typeId(noteTypes_[size_t(typeIdx_)]);
                notes_.push_back(n);
            }
        }
        sortNotes();
        dirty_ = statsDirty_ = true;
        flash(TextFormat("Filled section %d", s));
    }
    void setKeys(int k) {
        k = clampv(k, 1, kMaxKeys);
        if (k == keys_) return;
        snapshot();
        std::vector<EdNote> kept;
        int dropped = 0;
        for (EdNote n : notes_) {
            const int side = n.col >= keys_ ? 1 : 0, lane = n.col % keys_;
            if (lane >= k) { ++dropped; continue; }
            n.col = side * k + lane;
            kept.push_back(n);
        }
        notes_.swap(kept);
        keys_ = k;
        dirty_ = statsDirty_ = true;
        flash(dropped ? TextFormat("%d keys (%d notes past the last lane removed)", k, dropped) : TextFormat("%d keys", k));
    }

    // ------------------------------------------------------------- layout --
    // The event lane and both sides share the space between the panels
    // (x 250 to 860). Lanes are never narrower than 12 pixels: a chart with
    // more of them than fit (from 25 keys a side, up to 1024) scrolls sideways
    // under a fixed event lane (Ctrl + wheel, or the bar at the top).
    static constexpr float kGridL = 250, kGridW = 610, kMinLaneW = 12;
    float laneW() const { return std::max(kMinLaneW, std::min(48.0f, (kGridW - 20) / float(2 * keys_ + 1))); }
    bool wideGrid() const { return float(2 * keys_ + 1) * laneW() + 10 > kGridW + 0.5f; }
    float gridX() const {
        const float lw = laneW();
        if (wideGrid()) return kGridL + lw + 10 - colScroll_ * lw;
        const float total = float(2 * keys_ + 1) * lw + 10;
        return kGridL + (kGridW - total) * 0.5f + lw + 10;
    }
    float eventX() const { return wideGrid() ? kGridL : gridX() - laneW() - 10; }
    // The part of the screen the lanes are shown in.
    float viewL() const { return wideGrid() ? kGridL + laneW() + 10 : gridX(); }
    float viewR() const { return wideGrid() ? kGridL + kGridW : gridX() + laneW() * float(2 * keys_); }
    float maxColScroll() const { return wideGrid() ? std::max(0.0f, float(2 * keys_) - (viewR() - viewL()) / laneW()) : 0.0f; }
    void scrollColumns(float by) { colScroll_ = std::clamp(colScroll_ + by, 0.0f, maxColScroll()); }
    // The lane bar: where the view is among all the lanes (wide charts only).
    Rectangle laneBar() const { return {viewL(), 31, viewR() - viewL(), 7}; }
    float lineY() const { return 220.0f; }
    float pxPerMs() const { return 0.45f * zoom_; }
    // Psych's grid (issue #113): the lines are the cells' edges and a note
    // sits in its cell, its top on its time - a click puts it in the cell
    // under the mouse. The Lines grid: notes centred on the nearest line.
    bool cells() const { return grid_ == 0; }
    // How far below its time a note's centre is drawn: half a lane (a
    // square cell's) in Psych's grid, nothing on lines.
    float noteDrop() const { return cells() ? laneW() * 0.5f : 0.0f; }
    double cellBeat(double b) const { return std::floor(b / snapBeats() + 1e-9) * snapBeats(); }
    double timeAtY(float y) const { return cur_ + (y - lineY()) / pxPerMs(); }
    double snappedTimeAtY(float y) {
        const double b = beatAt(std::max(0.0, timeAtY(y)));
        return msAtBeat(cells() ? cellBeat(b) : snapBeat(b));
    }
    // The note of column `col` drawn under the point at y (-1: none): in
    // Psych's grid the one whose square, from its time down, holds it (the
    // latest: it is drawn over the others), on lines the nearest one within
    // its square. Exact placement: only a note in this very cell counts, so
    // one can go right after another one at a fine snap.
    long noteAtY(int col, float y) {
        const double tm = timeAtY(y), box = laneW() / pxPerMs();
        if (!exactPlace_) return edtools::noteAt(notes_, col, tm, box, cells());
        const double b = beatAt(std::max(0.0, tm));
        const double cb = cells() ? cellBeat(b) : snapBeat(b) - snapBeats() * 0.5;
        return edtools::noteAt(notes_, col, tm, box, cells(), msAtBeat(cb) - 1e-6, msAtBeat(cb + snapBeats()) - 1e-6);
    }
    // The event drawn under the point at y (-1: none), as noteAtY.
    long eventAtY(float y) {
        const double tm = timeAtY(y), sq = laneW() / pxPerMs();
        long best = -1;
        double bestD = 1e300;
        for (size_t i = 0; i < events_.size(); ++i) {
            const double et = events_[i].timeMs;
            const bool in = cells() ? (et <= tm && et > tm - sq) : std::fabs(et - tm) <= sq * 0.48;
            if (!in) continue;
            const double d = std::fabs(tm - et);
            if (d <= bestD) {
                bestD = d;
                best = long(i);
            }
        }
        return best;
    }
    bool mouseCell(int& col, double& t) {
        const Vector2 m = ui_.mouse;
        const float x0 = gridX();
        if (m.x < std::max(x0, viewL()) || m.x >= std::min(x0 + laneW() * 2 * keys_, viewR()) || m.y < 40 || m.y > gfx::H)
            return false;
        col = std::clamp(int((m.x - x0) / laneW()), 0, 2 * keys_ - 1);
        t = snappedTimeAtY(m.y);
        return t >= 0;
    }
    bool mouseEventCell(double& t) {
        const Vector2 m = ui_.mouse;
        if (m.x < eventX() || m.x >= eventX() + laneW() || m.y < 40 || m.y > gfx::H) return false;
        t = snappedTimeAtY(m.y);
        return t >= 0;
    }

    // The grid's mouse, as Psych's (issue #113): a click on a note removes it,
    // CTRL + click (or SHIFT + click) adds it to the selection or takes it out,
    // ALT + click selects it alone with the Note tab's type, a click on an
    // empty cell puts a note there (drag down: a hold), right click removes,
    // SHIFT + drag selects a box. A note is clicked where it is drawn.
    void handleGridMouse() {
        const Input& in = app().input;
        const bool shift = in.isDown(KEY_LEFT_SHIFT) || in.isDown(KEY_RIGHT_SHIFT);
        const bool ctrl = in.isDown(KEY_LEFT_CONTROL) || in.isDown(KEY_RIGHT_CONTROL);
        const bool alt = in.isDown(KEY_LEFT_ALT) || in.isDown(KEY_RIGHT_ALT);
        const bool tapSel = app().touchMode && touchSelect_;  // touch: SELECT on
        int col = 0;
        double t = 0;
        const bool inGrid = mouseCell(col, t);
        double et = 0;
        const bool inEvents = mouseEventCell(et);
        // Event lane: a click on an event selects it (the Events tab edits
        // it), elsewhere adds one; right click removes.
        if (inEvents && ui_.click) {
            const long hit = eventAtY(ui_.mouse.y);
            if (hit >= 0) {
                selEvent_ = hit;
            } else if (view_ & kViewLockEvents) {
                flash("The events lane is locked (Charting tab)");
            } else {
                snapshot();
                psych::ChartEvent e;
                e.timeMs = et;
                e.name = eventNames_.empty() ? std::string("Hey!") : eventNames_[size_t(eventIdx_)];
                e.v1 = eventV1_;
                e.v2 = eventV2_;
                events_.push_back(e);
                sortEvents();
                selEvent_ = findEvent(et, 0.01);
                dirty_ = statsDirty_ = true;
            }
            tab_ = 3;
            return;
        }
        if (inEvents && ui_.rclick) {
            const long hit = eventAtY(ui_.mouse.y);
            if (hit >= 0) {
                snapshot();
                events_.erase(events_.begin() + hit);
                selEvent_ = -1;
                dirty_ = statsDirty_ = true;
            }
            return;
        }
        // Box selection: SHIFT + drag on the grid.
        if (ui_.click && inGrid && shift) {
            boxing_ = true;
            boxA_ = ui_.mouse;
            return;
        }
        if (boxing_) {
            if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT)) {
                boxing_ = false;
                const float ya = std::min(boxA_.y, ui_.mouse.y), yb = std::max(boxA_.y, ui_.mouse.y);
                const float xa = std::min(boxA_.x, ui_.mouse.x), xb = std::max(boxA_.x, ui_.mouse.x);
                if (yb - ya < 4 && xb - xa < 4) {  // SHIFT + click: as CTRL + click (Psych 1.0)
                    const int c = int(std::floor((boxA_.x - gridX()) / laneW()));
                    const long hit = c >= 0 && c < 2 * keys_ ? noteAtY(c, boxA_.y) : -1;
                    if (hit >= 0) {
                        notes_[size_t(hit)].sel = !notes_[size_t(hit)].sel;
                        userSel_ = true;
                        statsDirty_ = true;
                    }
                    return;
                }
                // The notes drawn with their middle in the box.
                const double drop = noteDrop() / pxPerMs();
                const double ta = timeAtY(ya) - drop, tb = timeAtY(yb) - drop;
                const int ca = int(std::floor((xa - gridX()) / laneW())), cb = int(std::floor((xb - gridX()) / laneW()));
                if (!ctrl) clearSelection();
                int count = 0;
                for (auto r = notesIn(ta, tb); r.first != r.second; ++r.first)
                    if (r.first->col >= ca && r.first->col <= cb) {
                        r.first->sel = true;
                        ++count;
                    }
                userSel_ = true;
                statsDirty_ = true;
                flash(TextFormat("%s notes selected", fmtCountLL(ctrl ? selectedCount() : count).c_str()));
            }
            return;
        }
        if (ui_.click && inGrid) {
            const long hit = noteAtY(col, ui_.mouse.y);
            if (hit >= 0) {
                EdNote& n = notes_[size_t(hit)];
                if (ctrl || tapSel) {
                    n.sel = !n.sel;
                    userSel_ = true;
                } else if (alt) {
                    snapshotRange(n.t, n.t);
                    clearSelection();
                    EdNote& m = notes_[size_t(hit)];
                    m.sel = true;
                    m.type = typeId(noteTypes_[size_t(typeIdx_)]);
                    userSel_ = true;
                    dirty_ = true;
                } else {
                    snapshotRange(n.t, n.t);
                    notes_.erase(notes_.begin() + hit);
                    dirty_ = true;
                }
                statsDirty_ = true;
            } else if (!alt && !tapSel) {
                if (ezMode_) snapshot();
                else snapshotRange(t, t);
                if (!ctrl) {  // CTRL keeps the selection: the new note joins it
                    clearSelection();
                    userSel_ = false;
                }
                EdNote n;
                n.t = t;
                n.col = uint16_t(col);
                n.type = typeId(noteTypes_[size_t(typeIdx_)]);
                n.sel = true;
                insertNote(n);
                if (ezMode_) {  // JS Engine's EZ Spam Mode
                    ezPlaceSpam(n);
                    sortNotes();
                }
                dragging_ = true;
                dragT_ = t;
                dragCol_ = col;
                dirty_ = statsDirty_ = true;
            }
            tab_ = tab_ == 3 ? 2 : tab_;
        }
        if (dragging_ && IsMouseButtonDown(MOUSE_BUTTON_LEFT)) {
            // Drag down to stretch the new note into a hold: the holds drawn
            // (holdRuns_, stats()) are worked out again when its length
            // changes - on a snap, not every frame.
            if (const long i = findNote(dragT_, dragCol_, 0.01); i >= 0) {
                EdNote& n = notes_[size_t(i)];
                const double len = std::max(0.0, snappedTimeAtY(ui_.mouse.y) - n.t);
                if (len != n.len) {
                    n.len = len;
                    statsDirty_ = true;
                }
            }
        }
        if (in.mouseReleased(MOUSE_BUTTON_LEFT)) dragging_ = false;
        if (ui_.rclick && inGrid) {
            if (const long hit = noteAtY(col, ui_.mouse.y); hit >= 0) {
                snapshotRange(notes_[size_t(hit)].t, notes_[size_t(hit)].t);
                notes_.erase(notes_.begin() + hit);
                dirty_ = statsDirty_ = true;
            }
        }
    }

    // ----------------------------------------------------------- playback --
    void togglePlay() {
        if (playing_) { stopPlay(); return; }
        App& a = app();
        a.mixer.setTracks(inst_, voiceP_, voiceO_);
        a.mixer.setRate(playRate_);
        applyVolumes();
        a.mixer.play((cur_ - songOffset()) / 1000.0);
        playing_ = true;
        lastT_ = cur_;
        schedUpTo_ = cur_ - 1e-6;  // notes from here on sound
    }
    void stopPlay() {
        if (!playing_) return;
        app().mixer.pause();
        playing_ = false;
    }
    void applyVolumes() {
        Mixer& m = app().mixer;
        m.setTrackVolume(Mixer::kInst, muteInst_ ? 0.0f : float(instVol_));
        m.setTrackVolume(Mixer::kVoicePlayer, muteVoiceP_ ? 0.0f : float(voiceVol_));
        m.setTrackVolume(Mixer::kVoiceOpponent, muteVoiceO_ ? 0.0f : float(voiceVolO_));
    }
    // Hitsounds go to the mixer a little ahead of the song, each on its
    // note's own sample (see Mixer::hitAt): what is heard is the chart.
    void tickSounds(double from, double to) {
        Mixer& m = app().mixer;
        if (to < schedUpTo_ - 300.0 || to - from > 500) {  // a jump (seek, loop): from here again
            m.clearHits();
            schedUpTo_ = to;
        }
        const double ahead = to + 150.0;
        if (ahead > schedUpTo_ && (hitPlayer_ || hitOpponent_)) {
            auto it = std::upper_bound(notes_.begin(), notes_.end(), schedUpTo_, [](double v, const EdNote& n) { return v < n.t; });
            for (; it != notes_.end() && it->t <= ahead; ++it) {
                const bool player = it->col >= keys_;
                if (player ? !hitPlayer_ : !hitOpponent_) continue;
                m.hitAt((it->t - songOffset()) / 1000.0, player ? 0 : 1, float(player ? hitVolPlayer_ : hitVolOpponent_),
                        double(std::max<uint32_t>(1, it->stack)));
            }
        }
        schedUpTo_ = std::max(schedUpTo_, ahead);
        // The metronome (its volume and offset in the Charting tab): a beat's click metroOffset_ ms after it.
        if (metronome_ && std::floor(beatAt(to - metroOffset_)) != std::floor(beatAt(from - metroOffset_)))
            sfxPlay(Sfx::Scroll, float(metroVol_), int(std::floor(beatAt(to - metroOffset_))) % 4 == 0 ? 1.4f : 1.0f);
    }

    // ------------------------------------------------------------- saving --
    bool eventsInChart() const { return eventsFile_.empty() || !eventsSeparate_; }

#if defined(GH_ENABLE_GHX) || defined(GH_GHX_PORTABLE_READER)
    void validateGhxEvents(const fs::path& directory) const {
        if (!eventsFile_.empty() && eventsInChart())
            throw std::runtime_error("Enable Events in events.json to avoid playing external events twice");
        Chart metadata;
        metadata.events = events_;
        // Gameplay reads every events.json beside the selected file. A new
        // audio-only grid has not opened that file, so leave it untouched
        // and validate its events together with those about to be written.
        bool found = false;
        for (const auto& sibling : fs::directory_iterator(directory)) {
            if (!equalsI(pathStr(sibling.path().filename()), "events.json")) continue;
            if (found || !sibling.is_regular_file())
                throw std::runtime_error("ambiguous external events.json");
            found = true;
            std::string text;
            json::Document document;
            if (!readTextFile(pathStr(sibling.path()), text) || !document.parse(text))
                throw std::runtime_error("cannot read external events.json");
            if (!eventsInChart() && fs::equivalent(sibling.path(), toPath(eventsFile_))) continue;
            psych::parseEvents(document, metadata.events);
        }
        ghxMinScrollMultiplier(metadata);
    }
#endif

    static auto unchanged(std::string expected, const char* message) {
        return [expected = std::move(expected), message](const fs::path& path) {
            if (expected.empty() && path.empty()) return;
            std::string actual;
            if (expected.empty() || path.empty() || !sha256File(pathStr(path), actual) || actual != expected)
                throw std::runtime_error(message);
        };
    }

    std::string stageEvents(editor_files::Save& pending, const fs::path& events) {
        if (ambiguousEvents_ || (!eventsFile_.empty() && eventsHash_.empty()))
            throw std::runtime_error("unreadable or ambiguous events.json");
        auto staged = pending.stage(events, unchanged(eventsHash_, "events.json changed outside this editor"));
        const auto text = eventDocument();
        if (!writeText(staged, text)) throw std::runtime_error("could not write events.json");
        Sha256 hash;
        hash.update(text.data(), text.size());
        return hash.finishHex();
    }

    void stageGhxAudio(editor_files::Save& pending, const fs::path& dir) const {
        if (entry_->builtin) {
            if (!inst_) throw std::runtime_error("missing built-in instrumental");
            auto track = [&](const char* name, const PcmPtr& pcm) {
                if (pcm && !writeWav(pathStr(pending.stage(dir / name)), *pcm))
                    throw std::runtime_error("could not write built-in audio");
            };
            track("Inst.wav", inst_);
            track("Voices-Player.wav", voiceP_);
            track("Voices-Opponent.wav", voiceO_);
        } else if (entry_->autoChart) {
            const auto audio = toPath(entry_->inst);
            if (audio.empty() || !fs::is_regular_file(audio))
                throw std::runtime_error("missing song audio");
            const auto stem = toLower(pathStr(audio.stem()));
            if (fs::equivalent(audio.parent_path(), dir) &&
                (stem.rfind("inst", 0) == 0 || stem.rfind("voices", 0) == 0)) return;
            const auto dest = dir / toPath("Inst" + pathStr(audio.extension()));
            if (fs::exists(dest)) {
                if (!fs::is_regular_file(dest)) throw std::runtime_error("invalid instrumental destination");
                if (!fs::equivalent(audio, dest)) {
                    std::string digest;
                    if (!sha256File(entry_->inst, digest)) throw std::runtime_error("cannot read song audio");
                    unchanged(digest, "a different instrumental already exists")(dest);
                }
                return;
            }
            const auto staged = pending.stage(dest, unchanged({}, "instrumental destination changed"));
            std::error_code ec;
            fs::create_hard_link(audio, staged, ec);
            if (ec) fs::copy_file(audio, staged);
        }
    }

    std::string eventsJson() const {
        std::string o = "[";
        bool firstEv = true;
        for (size_t i = 0; i < events_.size();) {
            const double t = events_[i].timeMs;
            o += std::string(firstEv ? "" : ",") + "\n    [" + num(t) + ", [";
            bool firstSub = true;
            for (; i < events_.size() && events_[i].timeMs == t; ++i) {
                o += std::string(firstSub ? "" : ", ") + "[" + jsonStr(events_[i].name) + ", " + jsonStr(events_[i].v1) + ", " +
                     jsonStr(events_[i].v2) + "]";
                firstSub = false;
            }
            o += "]]";
            firstEv = false;
        }
        return o + (events_.empty() ? "]" : "\n  ]");
    }

    // The chart as Psych JSON. With `bin`, the skeleton of a binary chart
    // instead: the same JSON with each section's notes sent to `bin`, as
    // reading that JSON would give them (a .ghc saved without the JSON).
    std::string buildJson(bool withEvents, StreamedNotesBuilder* bin = nullptr, const AuthoredNoteSink& emit = {}) {
        // Sections up to the last note or event (at least one).
        int last = 0;
        if (!notes_.empty()) last = sectionAt(notes_.back().t);
        if (!events_.empty()) last = std::max(last, sectionAt(events_.back().timeMs));
        std::string o;
        Count total;
        for (const EdNote& n : notes_) addStackTo(n, total);
        o.reserve((bin || emit) ? size_t(last + 1) * 200 + 4096 : size_t(std::min<uint64_t>(total.sat64(), kMaxJsonNotes)) * 28 + 4096);
        o += "{\"song\": {\n  \"song\": " + jsonStr(title_) + ",\n  \"bpm\": " + num(sections_.empty() ? 120 : sections_[0].bpm) +
             ",\n  \"speed\": " + num(speed_) + ",\n  \"needsVoices\": " + (needsVoices_ ? "true" : "false") +
             ",\n  \"player1\": " + jsonStr(player_) + ",\n  \"player2\": " + jsonStr(opponent_);
        if (!gf_.empty()) o += ",\n  \"gfVersion\": " + jsonStr(gf_);
        if (!stage_.empty()) o += ",\n  \"stage\": " + jsonStr(stage_);
        if (keys_ != 4) o += ",\n  \"keyCount\": " + std::to_string(keys_) + ",\n  \"mania\": " + std::to_string(keys_ - 1);
        for (const auto& [k, v] : songExtras_) o += ",\n  " + jsonStr(k) + ": " + v;  // the Data tab's, and what else the chart had
        if (autoCharted_) o += ",\n  \"autochart\": true";
        o += ",\n  \"events\": " + (withEvents ? eventsJson() : std::string("[]"));
        o += ",\n  \"notes\": [";
        bool shortHolds = false;
        size_t ni = 0;
        double prevBpm = sections_.empty() ? 120 : sections_[0].bpm;
        for (int s = 0; s <= last; ++s) {
            const EdSection sec = section(s);
            const double a = sectionStart(s), b = sectionStart(s + 1);
            o += std::string(s ? "," : "") + "\n    {\"sectionBeats\": " + num(sec.beats) + ", \"lengthInSteps\": " +
                 std::to_string(int(std::lround(sec.beats * 4))) + ", \"mustHitSection\": " + (sec.mustHit ? "true" : "false");
            if (std::fabs(sec.bpm - prevBpm) > 1e-9) o += ", \"changeBPM\": true, \"bpm\": " + num(sec.bpm);
            else o += ", \"changeBPM\": false, \"bpm\": " + num(sec.bpm);
            prevBpm = sec.bpm;
            o += std::string(", \"altAnim\": ") + (sec.altAnim ? "true" : "false");
            o += std::string(", \"gfSection\": ") + (sec.gf ? "true" : "false");
            if (!sec.extras.empty()) o += ", " + sec.extras;
            o += ", \"sectionNotes\": " + (bin ? bin->beginArray() : std::string("["));
            // The six-decimal BPM and duration can both round down.
            // Include one unit in the last place on either side of the threshold.
            const double shortLimit = 15000.0 / std::max(1e-6, sec.bpm - 1e-6) * 0.999 + 1e-6;
            bool first = true;
            while (ni < notes_.size() && (notes_[ni].t < b - 0.5 || s == last)) {
                const EdNote& n = notes_[ni++];
                if (n.t < a - 0.5 && s != 0) continue;
                // Match parsePsych in the section actually written, including BPM changes.
                if (n.len > 0 && n.len <= shortLimit) shortHolds = true;
                // noteData is relative to the section's side: 0..K-1 is the side it focuses.
                const bool player = n.col >= keys_;
                const int lane = player ? n.col - keys_ : n.col;
                const int data = (player == sec.mustHit) ? lane : lane + keys_;
                if (bin) {
                    // As num() writes them (6 decimals), so both files hold the same chart.
                    const double t6 = std::round(n.t * 1e6) / 1e6, l6 = std::round(n.len * 1e6) / 1e6;
                    const std::string& type = n.type ? typeNames_[n.type] : kNoType;
                    // A stack: its notes listed one by one, kept as one note
                    // counting them all (any number: .ghc 6 / .ghb 4).
                    if (onceStacks_ || n.stack == 1) bin->add(t6, data, l6, type);
                    else {
                        Count small;
                        bin->addCount(t6, data, l6, type, stackRef(n, small));
                    }
                    continue;
                }
                const char* comma = emit ? "," : ", ";
                std::string one = "[" + num(n.t) + comma + std::to_string(data) + comma + num(n.len);
                if (n.type) one += comma + jsonStr(typeNames_[n.type]);
                one += "]";
                if (emit) {
                    if (n.stack != 1) throw std::runtime_error("GHX requires individual unit notes");
                    emit(uint32_t(s), one);
                    continue;
                }
                Count small;
                const uint64_t times = onceStacks_ ? 1 : std::max<uint64_t>(1, stackRef(n, small).sat64());  // (a JSON: kMaxJsonNotes at most)
                for (uint64_t k = 0; k < times; ++k) {  // stacked notes stay stacked
                    o += std::string(first ? "" : ", ") + one;
                    first = false;
                }
            }
            o += bin ? "}" : "]}";
        }
        o += "\n  ]";
        if (shortHolds) o += ",\n  \"shortHolds\": true";
        o += "\n}}\n";
        if (bin) bin->finish();
        return o;
    }

    // Where this chart is written. Mod and custom charts are saved in place
    // (the original is kept once as .bak); generated charts get a new file.
    // A chart file written in Psych's format (an FL Studio project, a
    // PulseForge chart or a V-Slice chart is not overwritten).
    static bool psychJsonFile(const std::string& path) {
        std::string file;
        int pattern = 0;
        if (!endsWithI(path, ".json") || flpChartPath(path, file, pattern)) return false;
        std::string head;
        if (FILE* f = std::fopen(path.c_str(), "rb")) {
            head.resize(4096);
            head.resize(std::fread(head.data(), 1, head.size(), f));
            std::fclose(f);
        }
        return head.find("\"pulseforge-") == std::string::npos;
    }

    std::string savePath() {
        const SongEntry& e = *entry_;
        const std::string key0 = songPathName(e.builtin ? title_ + " (edit)" : e.songKey);
        for (size_t i = 0; i < e.diffs.size(); ++i)
            if (e.diffs[i] == diff_ && i < e.chartPaths.size() && !e.chartPaths[i].empty() && e.metaPath.empty()) {
                if (psychJsonFile(e.chartPaths[i])) return e.chartPaths[i];
                // A binary chart: the Psych JSON beside it is what is saved (the .ghc follows).
                if (endsWithI(e.chartPaths[i], kBinaryChartExt) || endsWithI(e.chartPaths[i], kBigitChartExt) ||
                    endsWithI(e.chartPaths[i], kCountChartExt) || endsWithI(e.chartPaths[i], kAutoChartExt) ||
                    endsWithI(e.chartPaths[i], kGhxExt))
                    return pathStr(toPath(e.chartPaths[i]).replace_extension(".json"));
                // FL Studio / PulseForge: a Psych chart next to the original.
                std::string file = e.chartPaths[i];
                int pattern = 0;
                flpChartPath(e.chartPaths[i], file, pattern);
                std::string name = key0;
                const std::string d = toLower(diff_);
                if (d.rfind("normal", 0) != 0) name += "-" + songPathName(diff_);
                return pathStr(toPath(file).parent_path() / toPath(name + ".json"));
            }
        const std::string key = songPathName(e.builtin ? title_ + " (edit)" : e.songKey);
        const std::string file = key + (equalsI(diff_, "Normal") ? "" : "-" + toLower(diff_)) + ".json";
        if (e.builtin) return app().base + "songs/" + key + "/" + file;
        if (e.autoChart && !e.inst.empty()) {
            const fs::path audio = toPath(e.inst);
            const fs::path dir = audio.parent_path();
            // A loose audio file in songs/ gets its own folder.
            if (pathStr(dir) + "/" == app().base + "songs/" || toLower(pathStr(dir.filename())) == "songs")
                return pathStr(dir / toPath(key) / toPath(file));
            return pathStr(dir / toPath(file));
        }
        return pathStr(toPath(e.dataDir) / toPath(file));
    }

    static bool writeText(const fs::path& p, const std::string& text) {
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        out.write(text.data(), std::streamsize(text.size()));
        out.close();
        return bool(out);
    }

    // The chart as the game reads it with each stack as one note counting for
    // all of its notes (notes of a lane within 1 ms are one, as the game
    // merges them): what a count chart (.ghn) holds.
    bool chartForCount(Chart& out, std::string& err, bool withEvents) {
        StreamedNotes sn;
        StreamedNotesBuilder bin(sn);
        onceStacks_ = true;
        const std::string skeleton = buildJson(withEvents, &bin);
        onceStacks_ = false;
        if (!parseChartStreamed(skeleton, sn, diff_, out, err, true)) return false;
        std::vector<std::vector<const EdNote*>> byCol(size_t(2 * keys_));
        for (const EdNote& n : notes_)
            if (n.col < byCol.size()) byCol[n.col].push_back(&n);
        std::vector<size_t> at(byCol.size(), 0);
        for (Note& n : out.notes) {
            const size_t col = size_t(n.side ? keys_ + n.lane : n.lane);
            if (col >= byCol.size()) continue;
            const std::vector<const EdNote*>& v = byCol[col];
            size_t& i = at[col];
            while (i < v.size() && v[i]->t < n.time - 1.0) ++i;
            Count k;
            for (; i < v.size() && std::fabs(v[i]->t - n.time) < 1.0; ++i) addStackTo(*v[i], k);
            if (!k.isZero()) out.setCount(n, k);
        }
        out.finalize(out.tempo.empty() ? 120 : out.tempo.front().bpm);  // the totals again
        out.compressedSpam = compressedSpam_;  // what the chart came as (issue #51)
        return true;
    }

    // A chart with compressed spam (issue #51) is saved as iutk's .bin - God's
    // Hand's formats and JSON list notes, never one worth more: over the .bin
    // it came from, or beside the chart it came from (a count file of before
    // 2.5.0, a .raid), which then steps aside as .bak, as save() moves an old
    // .ghc, so that the .bin is the song's chart. True when a playtest began.
    bool saveCompressedSpam(const std::string& jsonPath, bool playtest) {
        App& a = app();
        std::string src;
        for (size_t i = 0; i < entry_->diffs.size() && i < entry_->chartPaths.size(); ++i)
            if (entry_->diffs[i] == diff_) src = entry_->chartPaths[i];
        std::string bin;
        if (endsWithI(src, ".bin")) bin = src;
        else if (!src.empty() && src.find('#') == std::string::npos)
            bin = src.substr(0, src.size() - pathStr(toPath(src).extension()).size()) + ".bin";
        else bin = jsonPath.substr(0, jsonPath.size() - pathStr(toPath(jsonPath).extension()).size()) + ".bin";
        Chart c;
        std::string err;
        std::error_code ec;
        const fs::path bp = toPath(bin);
        const bool saveEvents = !eventsInChart() || !events_.empty();
        const auto events = eventsFile_.empty() ? bp.parent_path() / "events.json" : toPath(eventsFile_);
        try {
            editor_files::Save pending;
            if (!chartForCount(c, err, eventsInChart()) || !writeFnc1(pathStr(pending.stage(bp)), c, err))
                throw std::runtime_error(err);
            auto nextEvents = saveEvents ? stageEvents(pending, events) : std::string();
            if (!src.empty() && src != bin && src.find('#') == std::string::npos && fs::exists(toPath(src), ec))
                pending.displace(toPath(src));
            pending.commit();
            if (saveEvents) eventsHash_ = std::move(nextEvents);
        } catch (const std::exception& ex) {
            flash(std::string("Could not save iutk .bin: ") + ex.what());
            return false;
        }
        std::string also;
        if (saveEvents) {
            eventsFile_ = pathStr(events);
            eventsSeparate_ = true;
            also = " + events.json";
        }
        dirty_ = false;
        flash(std::string(i18n::tr("Saved as iutk .bin (this chart has compressed spam, which God's Hand's formats and JSON do not hold): ")) +
              pathStr(bp.filename()) + also);
        // The song list again, so that Freeplay and the playtest play the .bin.
        if (!rescanTo(bp)) return false;
        if (playtest) {
            stopPlay();
            PlayRequest r;
            r.songId = songId_;
            r.diff = diff_;
            a.change(makePlay(r));
            return true;
        }
        return false;
    }
    // The songs scanned again (files came or went), and the editor on the song
    // and difficulty whose chart is `chart`.
    bool rescanTo(const fs::path& chart) {
        App& a = app();
        std::error_code ec;
        auto ours = [&](const std::string& cp) { return !cp.empty() && fs::equivalent(toPath(cp), chart, ec); };
        // The full preview's play screen points into the song list the scan
        // replaces: it goes first, and is made again for the song as it is now.
        if (full_) {
            full_.reset();
            reloadFull_ = true;
        }
        a.library.scan(a.base);
        std::string id = songId_;
        for (const SongEntry& s : a.library.songs())
            for (const std::string& cp : s.chartPaths)
                if (ours(cp)) id = s.id;
        entry_ = a.library.find(id);
        if (!entry_) return false;
        songId_ = id;
        for (size_t i = 0; i < entry_->chartPaths.size(); ++i)
            if (ours(entry_->chartPaths[i])) diff_ = entry_->diffs[i];
        return true;
    }
    std::string eventDocument() {
        return "{\"song\": {\n  \"events\": " + eventsJson() + ",\n  \"notes\": []\n}}\n";
    }

#ifdef GH_ENABLE_GHX
    std::shared_ptr<GhxProgress> ghxProgress_;
    std::future<std::string> ghxExport_;
    void exportGhxCopy(fs::path dest={}) {
        if(ghxExport_.valid())return;
        // The ordinary editor merges/edits stack counts. Only an ungrouped
        // chart is eligible; do not expand stacks to manufacture occurrences.
        if(autoCharted_||compressedSpam_||notes_.empty()||
           std::any_of(notes_.begin(),notes_.end(),[](const EdNote& n){return n.stack!=1;})){
            flash("GHX export requires individual unit notes; grouped/AutoChart data refused");
            return;
        }
        // The ordinary UI constructs its JSON in memory, unlike the
        // streaming converter. Keep very large charts on the streaming path.
        if(notes_.size()>1000000){flash("Use the streaming GHX converter for more than 1 million notes");return;}
        try {
            if(dest.empty()){
                dest=toPath(savePath());
                dest=dest.parent_path()/toPath(pathStr(dest.stem())+"-ghx-export.ghx");
            }
            if(dest.has_parent_path())std::filesystem::create_directories(dest.parent_path());
            if(fs::exists(fs::symlink_status(dest)))throw std::runtime_error("GHX destination already exists");
            // Snapshot editor state on the UI thread. The worker owns its input
            // and never touches the mutable editor, audio or graphics state.
            ghxProgress_=std::make_shared<GhxProgress>();
            ghxProgress_->total=notes_.size();
            ghxExport_=std::async(std::launch::async,[dest,expected=notes_.size(),json=buildJson(true),p=ghxProgress_]{
                const auto count=exportGeneratedGhx(dest,expected,[&](const fs::path& temporary){
                    std::ofstream out(temporary,std::ios::binary);
                    for(size_t off=0;off<json.size();){
                        if(p->cancel.load())throw std::runtime_error(kGhxStopped);
                        const auto size=std::min<size_t>(1u<<20,json.size()-off);
                        out.write(json.data()+off,std::streamsize(size));
                        if(!out)throw std::runtime_error("cannot stage editor JSON");
                        off+=size;
                    }
                    out.close();
                    if(!out)throw std::runtime_error("cannot close editor JSON");
                },p.get());
                return "Exported "+std::to_string(count)+" individual records: "+pathStr(dest.filename());
            });
        }catch(const std::exception& ex){flash(std::string("GHX export: ")+ex.what());}
    }
#endif
    bool save(bool playtest) {
        App& a = app();
        const std::string path = savePath();  // the JSON's place (the .ghc goes beside it)
        std::error_code ec;
        const fs::path p = toPath(path);
        fs::create_directories(p.parent_path(), ec);
        std::string ghcPath = path.substr(0, path.size() - pathStr(p.extension()).size()) + kBinaryChartExt;
        for (size_t i = 0; i < entry_->diffs.size() && i < entry_->chartPaths.size(); ++i)
            if (entry_->diffs[i] == diff_ && equalsI(entry_->chartPaths[i], ghcPath)) ghcPath = entry_->chartPaths[i];
        const fs::path gp = toPath(ghcPath);
        // The count chart: the one it was read from, or beside the JSON.
        std::string ghnPath = path.substr(0, path.size() - pathStr(p.extension()).size()) + kCountChartExt;
        for (size_t i = 0; i < entry_->diffs.size() && i < entry_->chartPaths.size(); ++i)
            if (entry_->diffs[i] == diff_ && (endsWithI(entry_->chartPaths[i], kCountChartExt) ||
                                             (autoCharted_ && endsWithI(entry_->chartPaths[i], kAutoChartExt))))
                ghnPath = entry_->chartPaths[i];
        if (autoCharted_ && !endsWithI(ghnPath, kAutoChartExt))
            ghnPath = ghnPath.substr(0, ghnPath.size() - std::strlen(kCountChartExt)) + kAutoChartExt;
        const fs::path np = toPath(ghnPath);
        const bool wantGhx = saveFormat_ == kSaveGhx;
        const fs::path hp = fs::path(p).replace_extension(kGhxExt);
        if (wantGhx) {
#if defined(GH_ENABLE_GHX) || defined(GH_GHX_PORTABLE_READER)
            try {
                validateGhxEvents(hp.parent_path());
                const auto data = toPath(entry_->dataDir);
                if (!data.empty() && fs::is_directory(data) && !fs::equivalent(data, hp.parent_path()))
                    validateGhxEvents(data);
            } catch (const std::exception& ex) {
                flash(std::string("Could not save chart: ") + ex.what());
                return false;
            }
            if (autoCharted_ || compressedSpam_ || notes_.empty() ||
                std::any_of(notes_.begin(), notes_.end(), [](const EdNote& n) { return n.stack != 1; })) {
                flash("GHX requires individual unit notes. Grouped notes, AutoChart and empty charts cannot be saved as GHX.");
                return false;
            }
#else
            flash("GHX support is disabled in this build");
            return false;
#endif
        }
        if (autoCharted_) saveFormat_ = kSaveGhn;
        const bool wantGhn = saveFormat_ == kSaveGhn;
        const bool wantJson = !wantGhx && !wantGhn && saveFormat_ != kSaveGhc;
        const bool wantGhc = !wantGhn && (saveFormat_ == kSaveGhc || saveFormat_ == kSaveBoth);
        const bool hadJson = fs::exists(p, ec), hadGhc = fs::exists(gp, ec), hadGhn = fs::exists(np, ec);
        Count listed;
        for (const EdNote& n : notes_) addStackTo(n, listed);
        if (compressedSpam_) return saveCompressedSpam(path, playtest);  // iutk .bin, the only place it goes (issue #51)
        if (wantJson && listed > Count(kMaxJsonNotes)) {
            flash("A JSON writes each of its " + listed.shown() + " notes out as text: Save as .ghc or .ghn (Song tab), which hold any number");
            return false;
        }
        // Match scanSongFolder's case-insensitive precedence. Gather before
        // writing, but only move a chart after its replacement has closed.
        std::vector<fs::path> displaced;
        if (!wantGhn) {
            const auto stem = pathStr(p.stem());
            for (fs::directory_iterator it(p.parent_path(), ec), end; !ec && it != end; it.increment(ec)) {
                const auto& file = it->path();
                if (!equalsI(pathStr(file.stem()), stem)) continue;
                const auto name = pathStr(file);
                if (wantGhx && (endsWithI(name, kGhxExt) || endsWithI(name, ".ghxs"))) {
                    if (authoredPath_.empty() || !fs::equivalent(file, hp, ec) || !fs::equivalent(file, authoredPath_, ec)) {
                        flash("A GHX or GHXS chart already exists here. Choose another name.");
                        return false;
                    }
                    continue;
                }
                if (!endsWithI(name, kCountChartExt) && !endsWithI(name, kBinaryChartExt) &&
                    !endsWithI(name, kBigitChartExt) && !hasGhxExtension(name)) continue;
                if (!it->is_regular_file(ec)) {
                    if (ec) break;
                    continue;
                }
                if (!wantGhc && hasGhxExtension(name) && isGhxChart(name)) {
                    flash("A GHX chart would hide this JSON. Keep both by saving as .ghc or choose another name.");
                    return false;
                }
                if ((endsWithI(name, kCountChartExt) && isCountChart(name)) ||
                    (!wantGhc && ((endsWithI(name, kBinaryChartExt) && isBinaryChart(name)) ||
                                  (endsWithI(name, kBigitChartExt) && isBigitChart(name)))))
                    displaced.push_back(file);
            }
            if (ec) {
                flash("Could not check the other charts in " + pathStr(p.parent_path()));
                return false;
            }
        }
        GhnStats ghn;
        try {
            editor_files::Save pending;
#if defined(GH_ENABLE_GHX) || defined(GH_GHX_PORTABLE_READER)
            std::string nextHash;
            if (wantGhx) {
                stageGhxAudio(pending, hp.parent_path());
                const auto expected = hp == authoredPath_ ? authoredHash_ : std::string();
                const auto staged = pending.stage(hp, unchanged(expected, "GHX destination changed outside this editor"));
                authored::save(staged, notes_.size(), [&](const AuthoredNoteSink& emit) {
                    return minifyJson(buildJson(eventsInChart(), nullptr, emit));
                });
                if (!sha256File(pathStr(staged), nextHash))
                    throw std::runtime_error("could not hash staged GHX");
            }
#endif
            if (wantJson) {
                const std::string json = buildJson(eventsInChart());
                if (!writeText(pending.stage(p), saveFormat_ == kSaveJsonCompressed ? minifyJson(json) : json))
                    throw std::runtime_error("could not write JSON");
            }
            if (wantGhn) {
                Chart chart;
                std::string err;
                if (!chartForCount(chart, err, eventsInChart())) throw std::runtime_error(err);
                chart.autoCharted = autoCharted_;
                if (!writeGhn(pathStr(pending.stage(np)), chart, err, &ghn)) throw std::runtime_error(err);
            }
            if (wantGhc) {
                StreamedNotes sn;
                StreamedNotesBuilder bin(sn);
                const std::string skeleton = buildJson(eventsInChart(), &bin);
                std::string err;
                if (!writeBinaryChart(pathStr(pending.stage(gp)), skeleton, sn, 3, err)) throw std::runtime_error(err);
            }
            auto nextEvents = eventsInChart() ? std::string() : stageEvents(pending, toPath(eventsFile_));
            for (const auto& old : displaced) pending.displace(old);
            pending.commit();
            if (!nextEvents.empty()) eventsHash_ = std::move(nextEvents);
#if defined(GH_ENABLE_GHX) || defined(GH_GHX_PORTABLE_READER)
            if (wantGhx) {
                authoredPath_ = hp;
                authoredHash_ = std::move(nextHash);
            }
#endif
        } catch (const std::exception& ex) {
            flash(std::string("Could not save chart: ") + ex.what());
            return false;
        }
        std::string note;
        if ((wantGhc || wantGhx) && !wantJson && hadJson) note = "; the .json beside it was left as it was";
        if (!displaced.empty()) note += "; earlier charts kept as backups";
        // GHX audio was already staged in the same save as the chart.
        if (!wantGhx && entry_->builtin) {
            if (inst_) writeWav(pathStr(p.parent_path() / "Inst.wav"), *inst_);
            if (voiceP_) writeWav(pathStr(p.parent_path() / "Voices-Player.wav"), *voiceP_);
            if (voiceO_) writeWav(pathStr(p.parent_path() / "Voices-Opponent.wav"), *voiceO_);
        } else if (!wantGhx && entry_->autoChart && !entry_->inst.empty()) {
            keepSongAudio(entry_->inst, pathStr(p.parent_path()));  // where the song list finds a charted song's audio
        }
        dirty_ = false;
        const Count total = listed;
        const bool hasGhc = fs::exists(gp, ec), hasJson = fs::exists(p, ec), hasGhn = fs::exists(np, ec);
        const std::string stem = pathStr(p.stem());
        const std::string wrote = wantGhx                ? pathStr(hp.filename())
                                  : wantGhn              ? pathStr(np.filename())
                                  : wantJson && wantGhc ? stem + ".json and .ghc"
                                  : wantGhc             ? stem + kBinaryChartExt
                                                         : pathStr(p.filename());
        flash("Saved " + wrote + " (" + (wantGhn ? ghn.total.shown() : total.shown()) + " notes, " +
              std::to_string(events_.size()) + " events)" + note);
        // New files, or a .ghc gone: rescan so Freeplay (and the playtest)
        // see the chart the game will now play.
        std::string id = songId_;
        if (wantGhx || entry_->builtin || entry_->autoChart || !displaced.empty() || hasGhc != hadGhc || hasJson != hadJson || hasGhn != hadGhn) {
            auto ours = [&](const std::string& cp) {
                if (wantGhx) return !cp.empty() && fs::equivalent(toPath(cp), hp, ec);
                return !cp.empty() &&
                       (fs::equivalent(toPath(cp), p, ec) || fs::equivalent(toPath(cp), gp, ec) || fs::equivalent(toPath(cp), np, ec));
            };
            // The full preview's play screen points into the song list the scan
            // replaces: it goes first, and is made again for the song as it is now.
            if (full_) {
                full_.reset();
                reloadFull_ = true;
            }
            a.library.scan(a.base);
            for (const SongEntry& s : a.library.songs())
                for (const std::string& cp : s.chartPaths)
                    if (ours(cp)) id = s.id;
            entry_ = a.library.find(id);
            if (!entry_) return false;
            songId_ = id;
            bool found = false;
            for (size_t i = 0; i < entry_->chartPaths.size() && i < entry_->diffs.size(); ++i)
                if (ours(entry_->chartPaths[i])) {
                    diff_ = entry_->diffs[i];
                    found = true;
                }
            if (wantGhx && !found) {
                flash("GHX saved but the song list could not select it. Check the chart name and audio.");
                return false;
            }
        }
        if (playtest) {
            stopPlay();
            PlayRequest r;
            r.songId = songId_;
            r.diff = diff_;
            a.change(makePlay(r));
            return true;
        }
        return false;
    }

    void flash(const std::string& s) {
        flash_ = s;
        flashAt_ = app().now;
    }

    // ------------------------------------------------------------ drawing --
    void drawGrid() {
        const Theme th = theme();
        const float lw = laneW(), x0 = gridX(), ly = lineY(), pp = pxPerMs(), ex = eventX();
        const int cols = 2 * keys_;
        const float gw = lw * cols;
        const double tTop = cur_ - (ly - 40) / pp, tBot = cur_ + (gfx::H - ly) / pp;
        // The lanes on screen [c0, c1): all of them, or a chart too wide for
        // the screen's part shown under its scroll (clipped to it).
        const bool wide = wideGrid();
        const float vl = viewL(), vr = viewR();
        const int c0 = wide ? std::clamp(int(std::floor((vl - x0) / lw)), 0, cols) : 0;
        const int c1 = wide ? std::clamp(int(std::ceil((vr - x0) / lw)), 0, cols) : cols;
        const Vector2 co = gfx::canvasOrigin();
        const float cs = gfx::canvasScale();
        auto clipLanes = [&](bool on) {
            if (!wide) return;
            if (on) BeginScissorMode(int(co.x + vl * cs), int(co.y + 40 * cs), int((vr - vl) * cs + 1), int((gfx::H - 40) * cs));
            else EndScissorMode();
        };
        const float gridR = std::min(x0 + gw, vr);  // where the lanes end on screen
        // Section backgrounds: the camera's side is lighter, gf sections tinted.
        const int s0 = sectionAt(std::max(0.0, tTop)), s1 = sectionAt(std::max(0.0, tBot));
        for (int s = s0; s <= s1; ++s) {
            const float ya = std::max(40.0f, ly + float((sectionStart(s) - cur_) * pp));
            const float yb = std::min(float(gfx::H), ly + float((sectionStart(s + 1) - cur_) * pp));
            if (yb <= ya) continue;
            const EdSection& sec = section(s);
            const Color on = sec.gf ? th.gf : th.on, off = th.off;
            clipLanes(true);
            DrawRectangleRec({x0, ya, lw * keys_, yb - ya}, sec.mustHit ? off : on);
            DrawRectangleRec({x0 + lw * keys_, ya, lw * keys_, yb - ya}, sec.mustHit ? on : off);
            clipLanes(false);
            DrawRectangleRec({ex, ya, lw, yb - ya}, th.events);
        }
        const float drop = noteDrop();  // Psych's grid: notes drawn from their time down
        if (cells()) {
            // Psych's checkerboard: every other cell a shade darker. A cell
            // is a snap; one too thin to see (far out, a fine snap) is
            // joined with the next ones.
            const double bt0 = beatAt(std::max(0.0, tTop)), bb = beatAt(std::max(0.0, tBot));
            const double pxPerBeat = 60000.0 / std::max(1e-6, bpmAt(cur_)) * pp;
            double rb = snapBeats();
            while ((rb * pxPerBeat < 8 || (bb - bt0) / rb > 300) && rb < 1e9) rb *= 2;
            const double bt = std::floor(bt0 / rb) * rb;
            for (double b = bt; b < bb; b += rb) {
                const float y = ly + float((msAtBeat(b) - cur_) * pp), y2 = ly + float((msAtBeat(b + rb) - cur_) * pp);
                const float ya = std::max(40.0f, y), yb = std::min(float(gfx::H), y2);
                if (yb <= ya) continue;
                const long long k = (long long)std::llround(b / rb);
                if ((k - 1) & 1) DrawRectangleRec({ex, ya, lw, yb - ya}, th.cell);  // the events lane too
                clipLanes(true);
                for (int c = c0 + int((k + c0 + 1) & 1); c < c1; c += 2) DrawRectangleRec({x0 + c * lw, ya, lw, yb - ya}, th.cell);
                clipLanes(false);
            }
        }
        if (wave_ > 0) {  // the waveform, behind the lines and notes
            clipLanes(true);
            drawWaveform(x0, lw, ly, pp);
            clipLanes(false);
        }
        // Beat / snap lines
        const double b0 = std::floor(beatAt(std::max(0.0, tTop))), b1 = std::ceil(beatAt(std::max(0.0, tBot)));
        for (double b = b0; b <= b1; b += snapBeats()) {
            const float y = ly + float((msAtBeat(b) - cur_) * pp);
            if (y < 40 || y > gfx::H) continue;
            const bool beat = std::fabs(b - std::round(b)) < 1e-6;
            if (!beat && !(view_ & kViewLines)) continue;  // View: snap lines off, the beats stay
            DrawRectangleRec({ex, y - 0.5f, gridR - ex, 1.0f}, beat ? th.beat : th.snap);
        }
        for (int s = s0; s <= s1 + 1; ++s) {  // section starts, numbered
            const float y = ly + float((sectionStart(s) - cur_) * pp);
            if (y < 40 || y > gfx::H) continue;
            DrawRectangleRec({ex, y - 1.5f, gridR - ex, 3.0f}, Color{170, 140, 220, 200});
            gfx::text(FontId::Ui, std::to_string(s), ex - 8, y - 10, 18, gfx::fade(th.ink, 0.6f), Align::Right);
        }
        clipLanes(true);
        for (int c = c0; c <= c1; ++c)
            DrawRectangleRec({x0 + c * lw - (c == keys_ ? 1.5f : 0.5f), 40, c == keys_ ? 3.0f : 1.0f, gfx::H - 40.0f},
                             c == keys_ ? Color{200, 170, 255, 200} : th.line);
        clipLanes(false);
        DrawRectangleRec({ex + lw, 40, 1, gfx::H - 40.0f}, th.line);
        // Events
        for (size_t i = 0; i < events_.size(); ++i) {
            const psych::ChartEvent& e = events_[i];
            const float y = ly + float((e.timeMs - cur_) * pp) + drop;
            if (y < 30 || y > gfx::H + 20) continue;
            const bool sel = long(i) == selEvent_;
            DrawRectangleRounded({ex + 4, y - lw * 0.32f, lw - 8, lw * 0.64f}, 0.3f, 6, sel ? kAccent : Color{150, 120, 220, 255});
            gfx::text(FontId::Ui, "E", ex + lw * 0.5f, y - 10, 18, Color{20, 12, 36, 255}, Align::Center);
            if (sel || (i + 1 < events_.size() && events_[i + 1].timeMs == e.timeMs && i + 1 == size_t(selEvent_))) {
                const bool darkInk = int(th.ink.r) + th.ink.g + th.ink.b < 384;
                gfx::text(FontId::Ui, e.name, ex - 8, y + 6, 16, darkInk ? Color{120, 70, 0, 255} : gfx::fade(kAccent, 0.9f), Align::Right);
            }
        }
        // Notes in view (sustains first). Only what is on screen is walked:
        // holds from as far back as the longest one, and where a pixel row is
        // already full of notes the rest of that row is jumped over, so a
        // chart of millions of notes draws as fast as a small one.
        auto byTime = [](const EdNote& n, double v) { return n.t < v; };
        const Stats& st = stats();
        const double msPerPx = 1.0 / std::max(1e-9, double(pp));
        clipLanes(true);
        if (st.maxLen > 0)
            for (int col = c0; col < c1; ++col) {
                const int dir = gfx::laneDir(keys_, col % keys_);
                const float cx = x0 + (col + 0.5f) * lw;
                forHoldRuns(col, tTop, tBot, [&](double a, double b) {
                    const float y = ly + float((a - cur_) * pp) + drop, yEnd = ly + float((b - cur_) * pp) + drop;
                    gfx::drawSustain(dir == gfx::kCenter ? gfx::kUp : dir, cx, std::max(y, -40.0f), std::min(yEnd, gfx::H + 40.0f),
                                     lw * 0.32f, 0.85f, yEnd < gfx::H + 40);
                });
            }
        // A note is ~lw tall: one every few pixels per column looks the same
        // as one per pixel, at a fraction of the drawing. The rows are the
        // chart's (rowPx pixels of its time, counted from its start), not the
        // screen's: as it scrolls, each row keeps its notes and the same ones
        // stay drawn - a spam chart's notes do not flicker (issue #104). A
        // row whose columns all have their note is jumped over, so a chart of
        // millions of notes draws as fast as a small one.
        const float rowPx = std::max(1.0f, lw * 0.08f);
        const double rowsPerMs = double(pp) / rowPx;
        const int inView = std::max(1, c1 - c0), rowCap = 64 * inView;  // the notes of a row looked at, at most
        std::vector<double>& lastRow = rowOfCol_;
        lastRow.assign(size_t(2 * kMaxKeys), -1e300);
        auto it = std::lower_bound(notes_.begin(), notes_.end(), tTop - 2 * msPerPx * lw, byTime);
        double row = -1e300;
        int covered = 0, walked = 0;
        while (it != notes_.end() && it->t <= tBot) {
            const EdNote& n = *it;
            const double r = std::floor(n.t * rowsPerMs);
            if (r != row) {
                row = r;
                covered = walked = 0;
            }
            if (!n.sel && (covered >= inView || walked >= rowCap)) {
                const auto next = std::lower_bound(it, notes_.end(), (r + 1) / rowsPerMs, byTime);
                it = next == it ? it + 1 : next;
                continue;
            }
            ++walked;
            ++it;
            const float y = ly + float((n.t - cur_) * pp) + drop;
            if (y < 30 || y > gfx::H + 30 || n.col >= 2 * kMaxKeys || n.col < c0 || n.col >= c1) continue;
            // Spam charts: one note a row in each column is enough to see them.
            if (lastRow[n.col] == r && !n.sel) continue;
            if (lastRow[n.col] != r) ++covered;
            lastRow[n.col] = r;
            VisNote v;
            v.t = n.t;
            v.cx = x0 + (n.col + 0.5f) * lw;
            v.y = y;
            v.dir = gfx::laneDir(keys_, n.col % keys_);
            v.mine = n.type < typeHurt_.size() && typeHurt_[n.type];
            v.typed = n.type != 0;
            v.type = n.type;
            v.sel = n.sel;
            v.stack = n.stack;
            if (n.stack != 1) v.count = stackLabel(n);
            vis_.push_back(v);
        }
        // Drawn texture by texture (each arrow direction has its own): a
        // change of texture is a new draw call, thousands of them per frame
        // on a spam chart otherwise.
        for (int d = 0; d <= gfx::kCenter; ++d)
            for (const VisNote& v : vis_)
                if (!v.mine && v.dir == d) gfx::drawNote(d, {v.cx, v.y}, lw * 0.82f, 1.0f);
        for (const VisNote& v : vis_) {
            if (v.mine) DrawCircleV({v.cx, v.y}, lw * 0.32f, Color{220, 40, 60, 255});
            else if (v.typed) DrawCircleV({v.cx + lw * 0.3f, v.y - lw * 0.3f}, 5, gfx::rgb(0xFFD54A));
            if (v.sel) DrawRectangleLinesEx({v.cx - lw * 0.48f, v.y - lw * 0.48f, lw * 0.96f, lw * 0.96f}, 2, th.light ? gfx::rgb(0x1E5ADC) : gfx::rgb(0xFFFFFF));
        }
        // "xN" (stacked notes) where it has room: in each 16 px of the chart a
        // column's first, unless the first of the 16 px before is nearer
        // than that - chosen by the chart, not the screen, so they hold still.
        LabelRoom labels(pp, 16.0f);
        for (const VisNote& v : vis_) {
            if (v.stack == 1) continue;
            const int c = std::clamp(int((v.cx - x0) / lw), 0, 2 * kMaxKeys - 1);
            if (!labels.fits(c, v.t, v.y)) continue;
            // As small as it must be to stay in its lane (a count of 19,729 digits too).
            const std::string label = "x" + v.count;
            float size = 14;
            if (const float w = gfx::measure(FontId::Ui, label, size).x; w > lw * 0.9f) size = std::max(7.0f, size * lw * 0.9f / w);
            gfx::text(FontId::Ui, label, v.cx + lw * 0.42f, v.y + 2, size, kAccent, Align::Right, 1.0f);
        }
        if ((view_ & kViewTypes) && lw >= 20) {  // View: each typed note's type, where it has room
            LabelRoom names(pp, 14.0f);
            for (const VisNote& v : vis_) {
                if (!v.typed || v.type >= typeNames_.size()) continue;
                const int c = std::clamp(int((v.cx - x0) / lw), 0, 2 * kMaxKeys - 1);
                if (!names.fits(c, v.t, v.y)) continue;
                std::string name = typeNames_[v.type];
                float size = 11;
                if (const float w = gfx::measure(FontId::Ui, name, size).x; w > lw * 0.98f) size = std::max(7.0f, size * lw * 0.98f / w);
                gfx::text(FontId::Ui, name, v.cx, v.y + lw * 0.26f, size, th.light ? gfx::rgb(0x8A5A00) : gfx::rgb(0xFFD54A), Align::Center, 1.0f);
            }
        }
        vis_.clear();
        clipLanes(false);
        // Mouse cursor cell / selection box
        int col = 0;
        double t = 0;
        if (boxing_) {
            const Rectangle r{std::min(boxA_.x, ui_.mouse.x), std::min(boxA_.y, ui_.mouse.y), std::fabs(ui_.mouse.x - boxA_.x),
                              std::fabs(ui_.mouse.y - boxA_.y)};
            DrawRectangleRec(r, Color{255, 255, 255, 30});
            DrawRectangleLinesEx(r, 1.5f, Color{255, 255, 255, 160});
        } else if (mouseCell(col, t)) {
            const float y = ly + float((t - cur_) * pp);
            const Color hi = th.light ? Color{0, 0, 0, 40} : Color{255, 255, 255, 40};
            clipLanes(true);
            if (const long hit = noteAtY(col, ui_.mouse.y); hit >= 0) {
                // The note a click removes (CTRL: selects).
                const float ny = ly + float((notes_[size_t(hit)].t - cur_) * pp) + drop, cx = x0 + (col + 0.5f) * lw;
                DrawRectangleLinesEx({cx - lw * 0.5f, ny - lw * 0.5f, lw, lw}, 2, Color{230, 60, 70, 220});
            } else if (cells()) {
                // The cell a click fills, the note to come faint at its top.
                const float y2 = ly + float((msAtBeat(beatAt(t) + snapBeats()) - cur_) * pp);
                DrawRectangleRec({x0 + col * lw, y, lw, std::max(2.0f, y2 - y)}, hi);
                gfx::drawNote(gfx::laneDir(keys_, col % keys_), {x0 + (col + 0.5f) * lw, y + drop}, lw * 0.82f, 0.35f);
            } else {
                DrawRectangleRec({x0 + col * lw + 2, y - lw * 0.45f, lw - 4, lw * 0.9f}, hi);
            }
            clipLanes(false);
        } else if (mouseEventCell(t)) {
            const float y = ly + float((t - cur_) * pp);
            const Color hi = th.light ? Color{0, 0, 0, 40} : Color{255, 255, 255, 40};
            if (cells()) DrawRectangleRec({ex, y, lw, lw}, hi);
            else DrawRectangleRec({ex + 2, y - lw * 0.45f, lw - 4, lw * 0.9f}, hi);
        }
        // Strum line and receptors
        DrawRectangleRec({ex - 6, ly - 2, gridR - ex + 12, 4}, Color{255, 220, 120, 220});
        clipLanes(true);
        for (int c = c0; c < c1; ++c) {
            const int dir = gfx::laneDir(keys_, c % keys_);
            gfx::drawReceptor(dir, {x0 + (c + 0.5f) * lw, ly + drop}, lw * 0.82f, Color{200, 190, 230, 120});
        }
        clipLanes(false);
        // Top bar
        DrawRectangleRec({0, 0, gfx::W, 40}, Color{8, 5, 14, 235});
        gfx::text(FontId::Ui, "EVENTS", ex + lw * 0.5f, 10, 16, gfx::fade(WHITE, 0.6f), Align::Center);
        if (!wide) {
            gfx::text(FontId::Ui, "OPPONENT", x0 + lw * keys_ * 0.5f, 8, 22, gfx::fade(WHITE, 0.75f), Align::Center);
            gfx::text(FontId::Ui, "PLAYER", x0 + lw * keys_ * 1.5f, 8, 22, gfx::fade(WHITE, 0.75f), Align::Center);
            return;
        }
        // A wide chart: each side's name over its part on screen, the lane
        // numbers (1 to the key count, each side) and the lane bar.
        for (int side = 0; side < 2; ++side) {
            const float a = std::max(vl, x0 + lw * keys_ * side), b = std::min(vr, x0 + lw * keys_ * (side + 1));
            if (b - a > 70) gfx::text(FontId::Ui, side ? "PLAYER" : "OPPONENT", (a + b) * 0.5f, 1, 17, gfx::fade(WHITE, 0.75f), Align::Center);
        }
        const int every = lw >= 24 ? 2 : 4;
        for (int c = c0; c < c1; ++c) {
            const int lane = c % keys_;
            if (lane % every != 0 && lane != keys_ - 1) continue;
            const float cx = x0 + (c + 0.5f) * lw;
            if (cx < vl + 4 || cx > vr - 4) continue;
            gfx::text(FontId::Ui, std::to_string(lane + 1), cx, 18, 12, gfx::fade(WHITE, 0.55f), Align::Center);
        }
        const Rectangle bar = laneBar();
        const float total = float(cols), shown = (vr - vl) / lw;
        DrawRectangleRounded(bar, 1.0f, 4, Color{40, 32, 60, 255});
        const float split = bar.x + bar.width * float(keys_) / total;  // where the player's lanes start
        DrawRectangleRec({split - 1, bar.y - 1, 2, bar.height + 2}, Color{200, 170, 255, 200});
        DrawRectangleRounded({bar.x + bar.width * colScroll_ / total, bar.y, std::max(8.0f, bar.width * shown / total), bar.height},
                             1.0f, 4, laneDrag_ ? kAccent : Color{170, 140, 220, 255});
    }

    // ---------------------------------------------------------- preview --
    // The preview window (Charting tab, issue #36), moved by its title bar
    // and resized by its corner: either the notes coming to the strums at the
    // song's scroll speed (quick), or the song as the game plays it - stage,
    // characters, Lua scripts and events of the chart as it is here, at the
    // editor's time (Psych's playtest from here, in a window).
    enum PreviewMode { kPreviewOff = 0, kPreviewNotes = 1, kPreviewFull = 2 };
    static constexpr float kTitleH = 20, kGrip = 16;

    Rectangle previewView() const {
        return {previewRect_.x, previewRect_.y + kTitleH, previewRect_.width, previewRect_.height - kTitleH};
    }
    void clampPreview() {
        previewRect_.width = clampv(previewRect_.width, 160.0f, gfx::W);
        previewRect_.height = clampv(previewRect_.height, 110.0f, gfx::H);
        previewRect_.x = clampv(previewRect_.x, 0.0f, gfx::W - previewRect_.width);
        previewRect_.y = clampv(previewRect_.y, 0.0f, gfx::H - previewRect_.height);
    }
    void savePreview() {
        Settings& s = app().settings;
        s.editorPreview = previewMode_;
        s.editorPreviewDown = previewDown_;
        s.editorPreviewBox[0] = previewRect_.x;
        s.editorPreviewBox[1] = previewRect_.y;
        s.editorPreviewBox[2] = previewRect_.width;
        s.editorPreviewBox[3] = previewRect_.height;
        app().saveSettings();
    }

    // Moving and resizing. True while the mouse is on the window (or holds it).
    bool previewMouse() {
        const Rectangle box = previewRect_;
        const Vector2 m = ui_.mouse;
        if (ui_.click && CheckCollisionPointRec(m, {box.x + box.width - kGrip, box.y + box.height - kGrip, kGrip, kGrip})) {
            previewDrag_ = 2;
            previewGrab_ = {box.x + box.width - m.x, box.y + box.height - m.y};
        } else if (ui_.click && CheckCollisionPointRec(m, {box.x, box.y, box.width, kTitleH})) {
            previewDrag_ = 1;
            previewGrab_ = {m.x - box.x, m.y - box.y};
        }
        if (previewDrag_ == 1) {
            previewRect_.x = m.x - previewGrab_.x;
            previewRect_.y = m.y - previewGrab_.y;
        } else if (previewDrag_ == 2) {
            previewRect_.width = m.x + previewGrab_.x - box.x;
            previewRect_.height = m.y + previewGrab_.y - box.y;
        }
        clampPreview();
        const bool held = previewDrag_ != 0;
        if (held && !IsMouseButtonDown(MOUSE_BUTTON_LEFT)) {
            previewDrag_ = 0;
            savePreview();
        }
        return held || CheckCollisionPointRec(m, box);
    }

    void drawPreviewWindow() {
        const Rectangle box = previewRect_, view = previewView();
        DrawRectangleRounded(box, 0.03f, 6, Color{8, 5, 14, 255});
        if (previewMode_ == kPreviewFull) drawFullPreview(view);
        else drawPreview(view);
        // Title bar (drag to move) and the corner (drag to resize).
        const bool hot = previewDrag_ == 1 || CheckCollisionPointRec(ui_.mouse, {box.x, box.y, box.width, kTitleH});
        DrawRectangleRec({box.x, box.y, box.width, kTitleH}, hot ? Color{70, 54, 108, 255} : Color{44, 34, 70, 255});
        std::string title = previewMode_ == kPreviewFull ? "PREVIEW  full visuals" : "PREVIEW  notes";
        if (previewDown_) title += "  (downscroll)";
        if (previewMode_ == kPreviewFull && editGen_ != fullGen_ && !autoRebuild()) title += "  - chart changed: Reload preview";
        BeginScissorMode(int(gfx::canvasOrigin().x + box.x * gfx::canvasScale()), int(gfx::canvasOrigin().y + box.y * gfx::canvasScale()),
                         int(box.width * gfx::canvasScale()), int(kTitleH * gfx::canvasScale()));
        gfx::text(FontId::Ui, title, box.x + 8, box.y + 2, 15, gfx::fade(WHITE, 0.8f));
        EndScissorMode();
        const float gx = box.x + box.width, gy = box.y + box.height;
        const Color gc = previewDrag_ == 2 ? kAccent : gfx::fade(WHITE, 0.45f);
        for (int i = 1; i <= 3; ++i)
            DrawLineEx({gx - 4.0f * i - 2, gy - 2}, {gx - 2, gy - 4.0f * i - 2}, 1.5f, gc);
        DrawRectangleRoundedLinesEx(box, 0.03f, 6, 1.5f, Color{110, 92, 150, 220});
    }

    // Notes only: the strums, and the notes coming up (down, in downscroll) to them.
    void drawPreview(const Rectangle box) {
        const int cols = 2 * keys_;
        const float lw = std::min(26.0f * std::max(1.0f, box.width / 228.0f), (box.width - 16) / float(cols));
        const bool down = previewDown_;
        const float x0 = box.x + (box.width - lw * cols) * 0.5f, recY = down ? box.y + box.height - 26 : box.y + 26;
        const double pp = 0.45 * speed_ * (lw / 112.0) * 1.6;  // pixels per ms, as Psych scales it
        const float sign = down ? -1.0f : 1.0f;
        const double ahead = (down ? recY - box.y : box.y + box.height - recY) / pp;
        const Vector2 o = gfx::canvasOrigin();
        const float cs = gfx::canvasScale();
        BeginScissorMode(int(o.x + box.x * cs), int(o.y + box.y * cs), int(box.width * cs), int(box.height * cs));
        for (int c = 0; c < cols; ++c)
            gfx::drawReceptor(gfx::laneDir(keys_, c % keys_), {x0 + (c + 0.5f) * lw, recY}, lw * 0.9f, Color{200, 190, 230, 150});
        const Stats& st = stats();
        if (st.maxLen > 0)  // the holds still to play, as runs (issue #95)
            for (int col = 0; col < cols; ++col) {
                const int dir = gfx::laneDir(keys_, col % keys_);
                const float cx = x0 + (col + 0.5f) * lw;
                forHoldRuns(col, cur_, cur_ + ahead, [&](double a, double b) {
                    if (b <= cur_) return;
                    const float y0 = a < cur_ ? recY : recY + sign * float((a - cur_) * pp);
                    const float yEnd = recY + sign * float((std::min(b, cur_ + ahead + 200.0) - cur_) * pp);
                    gfx::drawSustain(dir == gfx::kCenter ? gfx::kUp : dir, cx, y0, yEnd, lw * 0.3f, 0.8f, b <= cur_ + ahead + 200.0);
                });
            }
        // One note in each 2 px of the chart a column (the chart's rows, not
        // the screen's: the same notes stay drawn as it scrolls, issue #104);
        // a row whose columns all have one is jumped over.
        auto r = notesIn(cur_ - 1, cur_ + ahead);
        const double rowsPerMs = pp / 2.0;
        const int rowCap = 64 * cols;
        std::vector<double>& lastRow = rowOfCol_;
        lastRow.assign(size_t(2 * kMaxKeys), -1e300);
        double row = -1e300;
        int covered = 0, walked = 0;
        for (auto it = r.first; it != r.second;) {
            const EdNote& n = *it;
            const double rw = std::floor(n.t * rowsPerMs);
            if (rw != row) {
                row = rw;
                covered = walked = 0;
            }
            if (covered >= cols || walked >= rowCap) {
                const auto next = std::lower_bound(it, r.second, (rw + 1) / rowsPerMs, [](const EdNote& e, double v) { return e.t < v; });
                it = next == it ? it + 1 : next;
                continue;
            }
            ++walked;
            ++it;
            if (n.col >= 2 * kMaxKeys || int(n.col) >= cols || n.t < cur_ - 1) continue;  // not shown / played already
            if (lastRow[n.col] == rw) continue;
            ++covered;
            lastRow[n.col] = rw;
            VisNote v;
            v.cx = x0 + (n.col + 0.5f) * lw;
            v.y = recY + sign * float((n.t - cur_) * pp);
            v.dir = gfx::laneDir(keys_, n.col % keys_);
            v.mine = n.type < typeHurt_.size() && typeHurt_[n.type];
            vis_.push_back(v);
        }
        for (int d = 0; d <= gfx::kCenter; ++d)
            for (const VisNote& v : vis_)
                if (!v.mine && v.dir == d) gfx::drawNote(d, {v.cx, v.y}, lw * 0.9f, 1.0f);
        for (const VisNote& v : vis_)
            if (v.mine) DrawCircleV({v.cx, v.y}, lw * 0.3f, Color{220, 40, 60, 255});
        vis_.clear();
        EndScissorMode();
    }

    // While the preview plays: its own downscroll, no BOTPLAY text and no
    // sound effects (the editor's sound is the song's).
    struct PreviewScope {
        Settings& s;
        const bool down, botText;
        PreviewScope(Settings& st, bool d) : s(st), down(st.downscroll), botText(st.botplayText) {
            s.downscroll = d;
            s.botplayText = false;
            sfxMute(true);
        }
        ~PreviewScope() {
            s.downscroll = down;
            s.botplayText = botText;
            sfxMute(false);
        }
        PreviewScope(const PreviewScope&) = delete;
        PreviewScope& operator=(const PreviewScope&) = delete;
    };

    void edited() {
        ++editGen_;
        editAt_ = app().now;
    }
    // Changes to the chart start the preview again by themselves, unless the
    // chart is so large that writing it out takes a while (then the button).
    bool autoRebuild() const { return buildMs_ < 120.0; }

    // The game's own play screen, made again from the editor's chart when the
    // chart changes, the time goes back or downscroll is switched; between
    // those it plays on at the editor's time.
    void updateFullPreview(double dt) {
        App& a = app();
        if (previewMode_ != kPreviewFull && !advanced_) {  // the advanced editor always shows it
            full_.reset();
            fullDrawn_ = false;
            fullError_.clear();
            fullBack_ = false;
            return;
        }
        const bool idle = !IsMouseButtonDown(MOUSE_BUTTON_LEFT) && a.now - editAt_ > 0.35;
        bool rebuild = reloadFull_ || fullDown_ != previewDown_ || (editGen_ != fullGen_ && idle && autoRebuild());
        if (!full_ && fullError_.empty()) rebuild = true;  // just switched on
        // Back in time: what the scripts did cannot be undone, so it starts
        // again from there - once the line is let go, when it is dragged back
        // on the advanced editor's timeline (the picture waits meanwhile).
        if (full_ && !full_->previewFailed() && cur_ < fullMs_ - 1.0) {
            if (tlDrag_ == 3) fullBack_ = true;
            else rebuild = true;
        } else if (fullBack_ && cur_ >= fullMs_) {
            fullBack_ = false;  // forward again, past where it stopped
        }
        if (fullBack_ && tlDrag_ != 3) rebuild = true;
        if (rebuild) {
            fullBack_ = false;
            buildFull();
        }
        if (!full_ || fullBack_) return;
        fullMs_ = cur_;
        PreviewScope scope(a.settings, previewDown_);
        full_->setPreviewTime(cur_);
        full_->update(dt);
    }

    void buildFull() {
        App& a = app();
        reloadFull_ = false;
        fullGen_ = editGen_;
        fullDown_ = previewDown_;
        fullMs_ = cur_;
        fullError_.clear();
        full_.reset();  // one at a time: the old one gives back what it took first
        std::error_code ec;
        fs::create_directories(toPath(a.userDir + "cache"), ec);
        // Stacked notes (a count chart's, of any size) go to the preview as
        // they are - each stack one note counting for all of them, as the
        // game plays it - never written out one by one: the chart itself,
        // with no file.
        bool counted = autoCharted_ || compressedSpam_;  // an AutoChart chart keeps its mark (the shame watermark) in the preview
        for (const EdNote& n : notes_)
            if (n.stack != 1) {
                counted = true;
                break;
            }
        const std::string path = a.userDir + "cache/editor-preview.json";
        const double t0 = nowSec();
        std::shared_ptr<Chart> chart;
        if (counted) {
            chart = std::make_shared<Chart>();
            std::string err;
            if (!chartForCount(*chart, err, true)) {  // compressed spam stays compressed spam (issue #51)
                fullError_ = err.empty() ? "cannot build the preview" : err;
                return;
            }
            chart->autoCharted = autoCharted_;
        } else if (!writeText(toPath(path), buildJson(true))) {
            fullError_ = "cannot write " + path;
            return;
        }
        buildMs_ = (nowSec() - t0) * 1000.0;
        PlayRequest r;
        r.songId = songId_;
        r.diff = diff_;
        r.preview = true;
        if (chart) r.chart = std::move(chart);
        else r.chartFile = path;
        r.previewFromMs = std::max(0.0, cur_);
        full_ = std::make_unique<PlayState>(r);
        PreviewScope scope(a.settings, previewDown_);
        full_->setPreviewTime(r.previewFromMs);
        full_->enter();
    }

    // The play screen drawn into a picture the size of the window, shown there.
    void drawFullPreview(const Rectangle view) {
        App& a = app();
        const float cs = gfx::canvasScale();
        const int w = std::max(16, int(view.width * cs)), h = std::max(16, int(view.height * cs));
        if (full_ && full_->previewReady() && !gfx::frameTargetActive()) {
            if (!fullRt_.id || fullRt_.texture.width != w || fullRt_.texture.height != h) {
                if (fullRt_.id) UnloadRenderTexture(fullRt_);
                fullRt_ = LoadRenderTexture(w, h);
                SetTextureFilter(fullRt_.texture, TEXTURE_FILTER_BILINEAR);
            }
            gfx::endCanvas();
            gfx::beginFrameTarget(fullRt_);
            ClearBackground(BLACK);
            {
                PreviewScope scope(a.settings, previewDown_);
                full_->draw();
            }
            gfx::drawLetterbox();  // what is past the game's picture, as in the game's window
            gfx::endFrameTarget();
            gfx::beginCanvas();
            fullDrawn_ = true;
        }
        if (fullDrawn_ && fullRt_.id)
            DrawTexturePro(fullRt_.texture, {0, 0, float(fullRt_.texture.width), -float(fullRt_.texture.height)}, view, {0, 0}, 0, WHITE);
        std::string msg;
        if (!fullError_.empty()) msg = fullError_;
        else if (!full_) msg = "";
        else if (full_->previewFailed()) msg = full_->previewError().empty() ? "the song cannot be played" : full_->previewError();
        else if (!full_->previewReady()) msg = "Loading...";
        if (!msg.empty()) {
            if (fullDrawn_) DrawRectangleRec(view, gfx::fade(BLACK, 0.55f));
            gfx::text(FontId::Ui, msg, view.x + view.width * 0.5f, view.y + view.height * 0.5f - 10, 18, gfx::fade(WHITE, 0.85f),
                      Align::Center);
        }
    }

    // The chart a number of snaps further on (back, when negative).
    // Vortex: a note in this lane at the line, or the one there taken away.
    void vortexToggle(int col) {
        const double t = msAtBeat(snapBeat(beatAt(cur_)));
        snapshotRange(t, t);
        if (const long hit = findNote(t, col, 0.5); hit >= 0) {
            notes_.erase(notes_.begin() + hit);
        } else {
            EdNote n;
            n.t = t;
            n.col = uint16_t(col);
            n.type = typeId(noteTypes_[size_t(typeIdx_)]);
            insertNote(n);
        }
        dirty_ = statsDirty_ = true;
    }
    void stepBy(int steps) {
        if (playing_) stopPlay();
        const double b = snapBeat(beatAt(cur_)) + steps * snapBeats();
        cur_ = std::max(0.0, msAtBeat(b));
    }

    void drawInfo() {
        const float x = 18;
        float y = 56;
        auto line = [&](const std::string& s, Color c = kInk, float size = 18) {
            gfx::text(FontId::Ui, s, x, y, size, c);
            y += size + 5;
        };
        const bool touch = app().touchMode;
        DrawRectangleRounded({8, 48, 232, infoBottom() - 48}, 0.04f, 6, kPanel);
        line(title_, kAccent, 22);
        line(diff_ + (dirty_ ? "  (unsaved)" : ""), gfx::fade(WHITE, 0.7f));
        const int sec = sectionAt(cur_);
        const double beat = beatAt(cur_);
        line(fmtTime(cur_ / 1000.0) + TextFormat(".%03d  Step ", int(std::fmod(std::max(0.0, cur_), 1000.0))) +
             fmtInt((long long)std::floor(beat * 4)));
        line("Section " + fmtInt(sec) + TextFormat("  BPM %.2f", bpmAt(cur_)));
        line(TextFormat("Snap 1/%d  Zoom %.2fx", kSnaps[snapIdx_], zoom_));
        const Stats& st = stats();
        // The chart's notes as the options write counts (issue #104: every
        // digit, grouped): on more lines, smaller, when they need it; only a
        // count too long for the panel even so is shortened.
        {
            const std::string notes = "Notes " + fmtCount(st.total), evs = "Events " + fmtInt((long long)events_.size());
            const float bottom = infoBottom() - 8 - (st.selected ? 23.0f : 0.0f);
            if (gfx::measure(FontId::Ui, notes + "  " + evs, 18).x <= 220) {
                line(notes + "  " + evs);
            } else {
                bool drawn = false;
                for (float size : {18.0f, 15.0f, 12.0f, 10.0f}) {
                    const std::vector<std::string> rows = splitToWidth(notes, 220, size);
                    if (y + float(rows.size()) * (size + 5) + 23 > bottom) continue;
                    for (const std::string& r : rows) line(r, kInk, size);
                    drawn = true;
                    break;
                }
                if (!drawn) line("Notes " + shortCount(st.total));
                line(evs);
            }
        }
        if (st.selected) line("Selected " + fmtInt(st.selected), gfx::rgb(0x9AE6FF));
        y += 4;
        if (touch) {
            // Touchscreens (issue #61): the chart moves with these, as the
            // wheel and the keys move it (UP and DOWN go on while held).
            // SELECT: a tap on a note selects it (or not) instead of removing
            // it - CTRL + click, with no keyboard (issue #113); START / END
            // as HOME / END (issue #104).
            const float bw = 70, bh = 40, x2 = x - 6 + bw + 6, x3 = x2 + bw + 6;
            if (ui_.button({x - 6, y, bw, bh}, "UP")) {
                stepBy(-1);
                holdDir_ = -1;
                holdNext_ = app().now + 0.35;
            }
            if (ui_.button({x2, y, bw, bh}, "DOWN")) {
                stepBy(1);
                holdDir_ = 1;
                holdNext_ = app().now + 0.35;
            }
            if (ui_.button({x3, y, bw, bh}, "SELECT", touchSelect_)) touchSelect_ = !touchSelect_;
            y += bh + 6;
            if (ui_.button({x - 6, y, bw, bh}, "SEC -")) gotoSection(std::max(0, sectionAt(cur_) - 1));
            if (ui_.button({x2, y, bw, bh}, "SEC +")) gotoSection(sectionAt(cur_) + 1);
            if (ui_.button({x3, y, bw, bh}, "START")) cur_ = 0;
            y += bh + 6;
            if (ui_.button({x - 6, y, bw, bh}, "ZOOM -")) zoom_ = std::max(0.25f, zoom_ / 1.25f);
            if (ui_.button({x2, y, bw, bh}, "ZOOM +")) zoom_ = std::min(8.0f, zoom_ * 1.25f);
            if (ui_.button({x3, y, bw, bh}, "END")) cur_ = songLength();
            y += bh + 6;
            if (ui_.button({x - 6, y, bw, bh}, "SNAP -")) snapIdx_ = std::max(0, snapIdx_ - 1);
            if (ui_.button({x2, y, bw, bh}, "SNAP +")) snapIdx_ = std::min(int(std::size(kSnaps)) - 1, snapIdx_ + 1);
            if (ui_.button({x3, y, bw, bh}, "UNSEL")) clearSelection();
            return;
        }
        line("F1 keys and mouse, F6 advanced", gfx::fade(WHITE, 0.55f), 15);
        if (wideGrid()) line("Ctrl+wheel / top bar: lanes", gfx::fade(WHITE, 0.55f), 15);
    }

    // Touchscreens: the PLAY, SAVE, UNDO and BACK buttons sit at the top
    // right, over the panel's tabs; the panel then starts below them (as far
    // as they reach into the picture: on a screen of another shape they may
    // sit in the black bar above it).
    float panelShift() const {
        const App& a = app();
        if (!a.touchMode) return 0;
        std::vector<Rectangle> keys;
        a.touch.buttonRects(keys);
        float bottom = 0;
        for (const Rectangle& r : keys) {
            const Vector2 tl = gfx::toCanvas({r.x, r.y}), br = gfx::toCanvas({r.x + r.width, r.y + r.height});
            if (br.x > kPanelX - 8 && tl.y < 88) bottom = std::max(bottom, br.y);
        }
        return std::max(0.0f, bottom + 6 - 46);
    }

    // The tabbed panel. Immediate mode: drawing and clicks happen together.
    // Two rows of tabs; what a tab holds scrolls under them (the wheel over
    // the panel, the bar on its right, or a drag on its empty space).
    void drawPanel() {
        if (ui_.click) ui_.focus.clear();  // a click anywhere ends typing; a text field takes it back
        const float top = panelShift(), gap = top > 0 ? 6.0f : 8.0f;  // the rows a little closer when it moves down
        DrawRectangleRounded({kPanelX - 8, 46 + top, gfx::W - kPanelX, gfx::H - 54 - top}, 0.03f, 6, kPanel);
        static const char* tabs[] = {"Song", "Data", "Section", "Note", "Events", "Charting", "Spam", "Echo"};
        static const int tabIds[] = {0, 6, 1, 2, 3, 4, 5, 7};
        const float tw = (gfx::W - kPanelX - 16) / 4.0f;
        for (int i = 0; i < 8; ++i)
            if (ui_.button({kPanelX + float(i % 4) * tw, 52 + top + float(i / 4) * 34, tw - 4, 30}, tabs[i], tab_ == tabIds[i])) tab_ = tabIds[i];
        const float viewTop = 52 + top + 68 + 6, viewBot = gfx::H - 12;
        const Rectangle view{kPanelX - 8, viewTop, gfx::W - kPanelX, viewBot - viewTop};
        float& scroll = panelScroll_[size_t(tab_)];
        const float x = kPanelX, w = gfx::W - kPanelX - 30;  // room for the scroll bar
        float y = viewTop - scroll;
        auto row = [&](float h = 30) {
            const Rectangle r{x, y, w, h};
            y += h + gap;
            return r;
        };
        auto half = [&](int i) { return Rectangle{x + i * (w * 0.5f + 4), y, w * 0.5f - 4, 30}; };
        auto heading = [&](const std::string& s) {
            gfx::text(FontId::Ui, s, x, y, 18, kAccent);
            y += 26;
        };
        auto note = [&](const std::string& s) {
            gfx::text(FontId::Ui, s, x, y, 15, kDim);
            y += 20;
        };
        ui_.beginClip(view);
        const bool left = drawTab(tab_, x, w, gap, y, row, half, heading, note);
        ui_.endClip();
        if (left) return;  // the editor is leaving (save and play)
        scrollView(view, y + scroll - viewTop, scroll, panelDrag_, panelGrab_);  // what the tab holds past the bottom
    }
    // A view scrolled by the wheel, its bar on the right, or a drag on its
    // empty space (touchscreens): the panel's and the inspector's.
    void scrollView(const Rectangle view, float contentH, float& scroll, int& drag, float& grab) {
        const float maxScroll = std::max(0.0f, contentH - view.height + 8);
        const bool overView = CheckCollisionPointRec(ui_.mouse, view) && ui_.dropId.empty();
        if (overView && !ui_.used && ui_.wheel != 0) {
            scroll -= ui_.wheel * 64.0f;
            ui_.used = true;
        }
        const Rectangle bar{gfx::W - 22, view.y, 8, view.height};
        if (maxScroll > 0) {
            const float thumbH = std::max(30.0f, bar.height * view.height / (contentH + 8));
            const Rectangle thumb{bar.x, bar.y + (bar.height - thumbH) * (scroll / maxScroll), bar.width, thumbH};
            if (ui_.click && !ui_.used && CheckCollisionPointRec(ui_.mouse, {bar.x - 6, bar.y, bar.width + 12, bar.height})) {
                drag = 2;
                grab = ui_.mouse.y - thumb.y;
                ui_.used = true;
            } else if (ui_.click && !ui_.used && overView) {
                drag = 1;
                grab = ui_.mouse.y + scroll;
                ui_.used = true;
            }
            if (drag == 2) scroll = (ui_.mouse.y - grab - bar.y) / std::max(1.0f, bar.height - thumbH) * maxScroll;
            else if (drag == 1) scroll = grab - ui_.mouse.y;
            DrawRectangleRounded(bar, 1.0f, 4, Color{36, 28, 56, 255});
            DrawRectangleRounded(thumb, 1.0f, 4, drag == 2 ? kAccent : Color{150, 120, 220, 255});
        }
        if (drag && !IsMouseButtonDown(MOUSE_BUTTON_LEFT)) drag = 0;
        scroll = std::clamp(scroll, 0.0f, maxScroll);
    }

    // A tab's widgets, from y on. True when the editor is leaving.
    template <class Row, class Half, class Heading, class Note>
    bool drawTab(int tab, float x, float w, float gap, float& y, Row row, Half half, Heading heading, Note note) {
        switch (tab) {
            case 0: {  // Song
                if (ui_.text("title", row(), "Song", title_)) dataEdited();
                if (ui_.text("p1", row(), "Player", player_)) dataEdited();
                if (ui_.text("p2", row(), "Opponent", opponent_)) dataEdited();
                if (ui_.text("gf", row(), "Girlfriend", gf_)) dataEdited();
                if (ui_.text("stage", row(), "Stage", stage_)) dataEdited();
                double bpm = sections_.empty() ? 120 : sections_[0].bpm;
                if (ui_.stepper(row(), "BPM", bpm, 1, 0.01, kNoTop, "%.2f")) setSectionBpm(0, bpm);
                if (ui_.stepper(row(), "Scroll speed", speed_, 0.1, 0.01, kNoTop, "%.2f")) dataEdited();  // the preview scrolls at it
                double k = keys_;
                if (ui_.stepper(row(), "Keys", k, 1, 1, kMaxKeys, "%.0f")) setKeys(int(k));  // 1 to 1024 a side
                if (ui_.check(row(), "Needs voices", needsVoices_)) dirty_ = statsDirty_ = true;
                if (!eventsFile_.empty() && ui_.check(row(), "Events in events.json", eventsSeparate_)) dirty_ = statsDirty_ = true;
                if (autoCharted_) {
                    const Rectangle r = row();
                    gfx::text(FontId::Ui, "Save as: AutoChart .ghac (only)", r.x, r.y + 4, 17, kAccent);
                } else {
#if defined(GH_ENABLE_GHX) || defined(GH_GHX_PORTABLE_READER)
                    ui_.choice(row(), "Save as", {"Psych JSON", "Binary .ghc", "Both", "Count .ghn", "Compressed JSON", "GHX .ghx"}, saveFormat_);
#else
                    ui_.choice(row(), "Save as", {"Psych JSON", "Binary .ghc", "Both", "Count .ghn", "Compressed JSON"}, saveFormat_);
#endif
                }
                y += 6;
                if (ui_.button(half(0), "Save (F2)")) save(false);
                if (ui_.button(half(1), "Save and play") && save(true)) return true;
                y += 30 + gap;
#ifdef GH_ENABLE_GHX
                if (ui_.button(row(), "Export GHX copy (unit notes only)")) exportGhxCopy();
#endif
                if (ui_.button(half(0), "Reload audio")) reloadAudio();
                if (ui_.button(half(1), reloadArmed_ ? "Reload: unsaved, again" : "Reload chart")) reloadChart();
                y += 30 + gap;
                if (ui_.button(half(0), "Clear notes")) clearAll(true, false);
                if (ui_.button(half(1), "Clear events")) clearAll(false, true);
                y += 30 + gap;
                note("FL Studio (SNIFF): drop .flp, .fsc or MIDI files here");
                if (ui_.button(half(0), "Open FL Studio files"))
                    startPick(kPickFlp, "FL Studio projects, scores or MIDI files", "*.flp;*.fsc;*.mid;*.midi");
                if (ui_.button(half(1), flpMode_ == 1 ? "Several: overlaid" : flpMode_ == 2 ? "Several: one after another" : "Several: Auto"))
                    flpMode_ = (flpMode_ + 1) % 3;
                y += 30 + gap;
                note("C3-D#3 player, C4-D#4 opponent, F3/F#3 camera");
                y += 4;
                break;
            }
            case 6: {  // Data: what Psych 1.0 and JS Engine keep in the song (issue #86)
                const float lw = 128;
                auto dataText = [&](const char* id, const char* label, const char* key) {
                    std::string v = edtools::extraText(songExtras_, key);
                    if (ui_.text(id, row(), label, v, lw)) {
                        edtools::setExtraText(songExtras_, key, v);
                        dataEdited();
                    }
                };
                heading("Game over (Psych 1.0)");
                dataText("goChar", "Character", "gameOverChar");
                dataText("goSound", "Death sound", "gameOverSound");
                dataText("goLoop", "Loop music", "gameOverLoop");
                dataText("goEnd", "Retry music", "gameOverEnd");
                y += 4;
                heading("Notes");
                dataText("arrowSkin", "Note skin", "arrowSkin");
                dataText("splashSkin", "Splash skin", "splashSkin");
                bool rgb = edtools::extraBool(songExtras_, "disableNoteRGB");
                if (ui_.check(row(), "Disable note RGB (the skin's own colours)", rgb)) {
                    edtools::setExtraBool(songExtras_, "disableNoteRGB", rgb);
                    dataEdited();
                }
                double off = edtools::extraNum(songExtras_, "offset");
                if (ui_.stepper(row(), "Audio offset (ms)", off, 1, -600000, 600000, "%.1f")) {
                    edtools::setExtraNum(songExtras_, "offset", off);
                    dataEdited();
                }
                note("Psych 1.0's audio offset: the chart's time is the audio's plus this.");
                y += 4;
                heading("JS Engine");
                dataText("credit", "Credit", "songCredit");
                dataText("creditBar", "Credit bar", "songCreditBarPath");
                dataText("creditIcon", "Credit icon", "songCreditIcon");
                dataText("window", "Window name", "windowName");
                dataText("audioName", "Audio name", "specialAudioName");
                dataText("eventsName", "Events name", "specialEventsName");
                static const std::vector<std::string> key7 = {"None", "Game Over", "Go to Song", "Close Game", "Play Video"};
                const std::string cur7 = edtools::extraText(songExtras_, "event7");
                int idx7 = 0;
                for (size_t i = 1; i < key7.size(); ++i)
                    if (equalsI(cur7, key7[i])) idx7 = int(i);
                if (ui_.choice(row(), "Key 7 does", key7, idx7, lw)) {
                    edtools::setExtraText(songExtras_, "event7", idx7 ? key7[size_t(idx7)] : std::string());
                    dataEdited();
                }
                if (idx7 == 2 || idx7 == 4) dataText("event7Value", idx7 == 2 ? "Song" : "Video", "event7Value");
                note("Pressing 7 in the song: None opens the chart editor.");
                if (!songExtras_.empty()) {
                    y += 4;
                    heading("Everything else the chart holds");
                    for (const auto& [k, v] : songExtras_) note(k + ": " + (v.size() > 40 ? v.substr(0, 40) + "..." : v));
                }
                break;
            }
            case 1: {  // Section
                const int s = sectionAt(cur_);
                section(s + 1);  // where it ends, for the tools
                heading(TextFormat("Section %d", s));
                bool must = section(s).mustHit, gf = section(s).gf, alt = section(s).altAnim;
                bool cross = edtools::sectionFlag(section(s).extras, "crossFade");
                if (ui_.check(row(), "Must hit section (camera on the player)", must)) { snapshot(); section(s).mustHit = must; dirty_ = statsDirty_ = true; }
                if (ui_.check(row(), "GF section (girlfriend sings)", gf)) { snapshot(); section(s).gf = gf; dirty_ = statsDirty_ = true; }
                if (ui_.check(row(), "Alt animation (opponent)", alt)) { snapshot(); section(s).altAnim = alt; dirty_ = statsDirty_ = true; }
                if (ui_.check(row(), "Cross fade (JS Engine: singers leave ghosts)", cross)) {
                    snapshot();
                    edtools::setSectionFlag(section(s).extras, "crossFade", cross);
                    dirty_ = statsDirty_ = true;
                }
                double beats = section(s).beats;
                if (ui_.stepper(row(), "Beats", beats, 0.25, 0.125, kNoTop, "%.3g")) {
                    snapshot();
                    section(s).beats = beats;
                    rebuildStarts();
                    dirty_ = statsDirty_ = true;
                }
                // Time signature: 7/16 is 7 sixteenth notes, 1.75 beats (Psych's sectionBeats).
                {
                    static const std::vector<std::string> dens = {"/2", "/4", "/8", "/16", "/32"};
                    static const int denVal[] = {2, 4, 8, 16, 32};
                    int di = 1;
                    double num = section(s).beats;
                    for (int k : {1, 2, 3, 4, 0}) {  // 4/4 rather than 2/2, 7/16 for 1.75 beats
                        const double n = section(s).beats * denVal[k] / 4.0;
                        if (std::fabs(n - std::round(n)) < 1e-6) { di = k; num = std::round(n); break; }
                    }
                    const Rectangle r = row();
                    gfx::text(FontId::Ui, "Time signature", r.x, r.y + 6, 18, kDim);
                    double numEdit = num;
                    int denEdit = di;
                    const bool c1 = ui_.stepper({r.x + 130, r.y, 150, r.height}, "", numEdit, 1, 1, kNoTop, "%.0f");
                    const bool c2 = ui_.choice({r.x + 286, r.y, r.width - 286, r.height}, "", dens, denEdit, 0);
                    if (c1 || c2) {
                        snapshot();
                        section(s).beats = std::max(0.125, std::round(numEdit) * 4.0 / denVal[denEdit]);
                        rebuildStarts();
                        dirty_ = statsDirty_ = true;
                    }
                }
                if (ui_.button(row(), "Same length for every section after this")) {
                    snapshot();
                    for (int k = s + 1; k < int(sections_.size()); ++k) sections_[size_t(k)].beats = section(s).beats;
                    rebuildStarts();
                    dirty_ = statsDirty_ = true;
                }
                double sbpm = section(s).bpm;
                if (ui_.stepper(row(), "Section BPM", sbpm, 1, 0.01, kNoTop, "%.2f")) setSectionBpm(s, sbpm);
                y += 4;
                // Psych 1.0: copying, pasting and clearing take the notes, the events or both.
                {
                    const Rectangle r = row();
                    gfx::text(FontId::Ui, "Copy, paste, clear:", r.x, r.y + 6, 18, kDim);
                    ui_.check({r.x + 170, r.y, 100, r.height}, "Notes", affectNotes_);
                    ui_.check({r.x + 270, r.y, 110, r.height}, "Events", affectEvents_);
                }
                {
                    const float tw3 = (w - 8) / 3.0f;
                    if (ui_.button({x, y, tw3 - 2, 30}, "Copy section")) copySection();
                    if (ui_.button({x + tw3 + 2, y, tw3 - 2, 30}, "Cut section")) cutSection();
                    if (ui_.button({x + 2 * tw3 + 4, y, tw3 - 2, 30}, "Paste section")) pasteSection();
                    y += 30 + gap;
                }
                if (ui_.button(half(0), "Clear the section")) clearSection(affectNotes_, affectEvents_);
                if (ui_.button(half(1), "Duet (both sides)"))
                    sectionTool("Duet", [&](double a, double b) { return edtools::duet(notes_, a - 0.5, b - 0.5, keys_); });
                y += 30 + gap;
                if (ui_.button(half(0), "Swap sides")) swapSides();
                if (ui_.button(half(1), "Mirror lanes")) mirror();
                y += 30 + gap;
                // Threadripper's section tools.
                if (ui_.button(half(0), "Flip (end to start)"))
                    sectionTool("Flipped", [&](double a, double b) { return edtools::flip(notes_, a, b, 60000.0 / bpmAt(a + 0.5)); });
                if (ui_.button(half(1), "Random lanes"))
                    sectionTool("New lanes", [&](double a, double b) {
                        return edtools::randomLanes(notes_, a - 0.5, b - 0.5, keys_, uint64_t(std::chrono::steady_clock::now().time_since_epoch().count()));
                    });
                y += 30 + gap;
                {
                    const Rectangle r = row();
                    ui_.stepper({r.x, r.y, r.width * 0.55f, r.height}, "Jacks", jackAmount_, 1, 1, 64, "%.0f");
                    if (ui_.button({r.x + r.width * 0.55f + 6, r.y, r.width * 0.45f - 6, r.height}, "Add jacks"))
                        sectionTool("Jacks added", [&](double a, double b) {
                            return edtools::addJacks(notes_, a - 0.5, b - 0.5, 15000.0 / bpmAt(a + 0.5), int(jackAmount_), b - 0.5);
                        });
                }
                {
                    static const std::vector<std::string> sides = {"Opponent", "Player", "Both"};
                    const Rectangle r = row();
                    ui_.choice({r.x, r.y, r.width * 0.42f, r.height}, "Side", sides, sideIdx_, 44);
                    const float bx = r.x + r.width * 0.42f + 6, bw = (r.width * 0.58f - 12) * 0.5f;
                    if (ui_.button({bx, r.y, bw, r.height}, "Clear it"))
                        sectionTool("Cleared", [&](double a, double b) { return edtools::clearSide(notes_, a - 0.5, b - 0.5, keys_, sideIdx_); });
                    if (ui_.button({bx + bw + 6, r.y, bw, r.height}, "Note type"))
                        sectionTool("Typed", [&](double a, double b) {
                            return edtools::setSideType(notes_, a - 0.5, b - 0.5, keys_, sideIdx_, typeId(noteTypes_[size_t(typeIdx_)]));
                        });
                }
                note("Note type: the one of the Note tab.");
                y += 4;
                heading("Copying sections");
                ui_.stepper(row(), "Sections back", copyBack_, 1, 1, std::max(1.0, double(sections_.size())), "%.0f");
                if (ui_.button(row(), "Copy notes from that section")) copyLastSection(int(copyBack_));
                ui_.stepper(row(), "Sections to fill", repeatNext_, 1, 1, 100000, "%.0f");
                {
                    static const std::vector<std::string> cams = {"From the copied", "Opponent", "Player", "GF"};
                    ui_.choice(row(), "Their camera", cams, repeatCam_, 128);
                }
                ui_.check(row(), "Copies change sides", repeatSwap_);
                if (ui_.button(row(), "Repeat: each gets the one Sections back")) repeatSections(int(copyBack_), s, s + int(repeatNext_) - 1);
                if (ui_.button(row(), "Copy this section into the next ones")) repeatSections(1, s + 1, s + int(repeatNext_));
                // JS Engine: a range of sections to the clipboard (paste puts it at the line).
                {
                    const Rectangle r = row();
                    gfx::text(FontId::Ui, "Sections", r.x, r.y + 6, 18, kDim);
                    const double top = std::max(0.0, double(sections_.size()) - 1);
                    ui_.stepper({r.x + 80, r.y, 150, r.height}, "", rangeFrom_, 1, 0, top, "%.0f");
                    gfx::text(FontId::Ui, "to", r.x + 238, r.y + 6, 18, kDim);
                    ui_.stepper({r.x + 262, r.y, r.width - 262, r.height}, "", rangeTo_, 1, 0, top, "%.0f");
                }
                {
                    const float tw3 = (w - 8) / 3.0f;
                    if (ui_.button({x, y, tw3 - 2, 30}, "Copy them")) copySectionRange(int(rangeFrom_), int(rangeTo_));
                    if (ui_.button({x + tw3 + 2, y, tw3 - 2, 30}, "Clear them")) clearSectionRange(int(rangeFrom_), int(rangeTo_));
                    if (ui_.button({x + 2 * tw3 + 4, y, tw3 - 2, 30}, "Go to the first")) gotoSection(int(std::min(rangeFrom_, rangeTo_)));
                    y += 30 + gap;
                }
                if (ui_.button(row(), "Select all notes of the section (Ctrl+A)")) selectSection();
                break;
            }
            case 2: {  // Note
                EdNote* n = firstSelected();
                const int count = selectedCount();
                heading(count == 0 ? std::string("No note selected") : count == 1 ? std::string("Selected note")
                                                                                   : TextFormat("%d notes selected", count));
                if (ui_.choice(row(), "Type", noteTypes_, typeIdx_))
                    applyToSelection([&](EdNote& e) { e.type = typeId(noteTypes_[size_t(typeIdx_)]); });
                if (n) {
                    double t = n->t;
                    if (ui_.stepper(row(), "Time (ms)", t, 60000.0 / bpmAt(n->t) * snapBeats(), 0, kNoTop, "%.1f")) {
                        const double d = t - n->t;
                        applyToSelection([&](EdNote& e) { e.t = std::max(0.0, e.t + d); });
                    }
                    double len = n->len;
                    if (ui_.stepper(row(), "Hold (ms)", len, 60000.0 / bpmAt(n->t) * snapBeats(), 0, kNoTop, "%.1f"))
                        applyToSelection([&](EdNote& e) { e.len = len; });
                    Count st = stackOf(*n);  // any number of notes, typed or stepped (issue #36)
                    if (ui_.countStepper(row(), "Stacked notes", st)) applyToSelection([&](EdNote& e) { setStack(e, st); });
                    if (ui_.button(half(0), "Delete")) deleteSelection();
                    if (ui_.button(half(1), "Unselect")) clearSelection();
                    y += 30 + gap;
                }
                y += 6;
                heading("Spam tools");
                ui_.countStepper(row(), "Stack amount", stackAmount_);
                if (ui_.button(row(), "Stack the selected notes")) {
                    const Count k = stackAmount_;
                    applyToSelection([&](EdNote& e) { setStack(e, k); });
                }
                static const std::vector<std::string> patterns = {"One lane", "Stairs up", "Stairs down", "Random", "Zigzag"};
                static const std::vector<std::string> sides = {"Opponent", "Player", "Both"};
                ui_.choice(row(), "Pattern", patterns, fillPattern_);
                if (fillPattern_ == 0) {
                    double lane = fillLane_;
                    if (ui_.stepper(row(), "Lane", lane, 1, 0, keys_ - 1, "%.0f")) fillLane_ = int(lane);
                }
                ui_.choice(row(), "Side", sides, fillSide_);
                if (ui_.button(row(), "Fill the section (one note per snap)")) fillSection(fillPattern_, fillSide_);
                break;
            }
            case 3: {  // Events: each built-in event's values field by field (issue #86)
                psych::ChartEvent* e = selEvent_ >= 0 && selEvent_ < long(events_.size()) ? &events_[size_t(selEvent_)] : nullptr;
                if (e) {
                    // Events sharing this time: step through them.
                    int first = int(selEvent_), lastI = int(selEvent_);
                    while (first > 0 && events_[size_t(first - 1)].timeMs == e->timeMs) --first;
                    while (lastI + 1 < int(events_.size()) && events_[size_t(lastI + 1)].timeMs == e->timeMs) ++lastI;
                    heading(TextFormat("Event %d of %d at %.0f ms", int(selEvent_) - first + 1, lastI - first + 1, e->timeMs));
                    if (ui_.button(half(0), "< previous")) selEvent_ = selEvent_ > first ? selEvent_ - 1 : lastI;
                    if (ui_.button(half(1), "next >")) selEvent_ = selEvent_ < lastI ? selEvent_ + 1 : first;
                    y += 30 + gap;
                    int idx = int(std::find(eventNames_.begin(), eventNames_.end(), e->name) - eventNames_.begin());
                    if (idx >= int(eventNames_.size())) {
                        eventNames_.push_back(e->name);
                        idx = int(eventNames_.size()) - 1;
                    }
                    if (ui_.dropdown("evname", row(), "Event", eventNames_, idx, 64)) {
                        snapshot();
                        e->name = eventNames_[size_t(idx)];
                        eventIdx_ = idx;
                        dirty_ = statsDirty_ = true;
                    }
                    double t = e->timeMs;
                    if (ui_.stepper(row(), "Time (ms)", t, 60000.0 / bpmAt(e->timeMs) * snapBeats(), 0, kNoTop, "%.1f")) {
                        snapshot();
                        moveEvent(selEvent_, t);
                        e = &events_[size_t(selEvent_)];
                    }
                    psych::ChartEvent before = *e;
                    if (drawEventFields(e->name, e->v1, e->v2, "evf", row)) eventEdited(before);
                    if (ui_.text("ev1", row(), "Value 1", e->v1)) eventEdited(before);
                    if (ui_.text("ev2", row(), "Value 2", e->v2)) eventEdited(before);
                    drawEventHelp(e->name, y);
                    if (const edtools::EventField* d = durField(e->name))
                        note(TextFormat("Lasts until %.0f ms (%s)", eventEndMs(*e), d->label));
                    if (ui_.button(half(0), "Add here")) {
                        snapshot();
                        psych::ChartEvent c = *e;
                        events_.insert(events_.begin() + selEvent_ + 1, c);
                        ++selEvent_;
                        dirty_ = statsDirty_ = true;
                    }
                    if (ui_.button(half(1), "Remove")) {
                        snapshot();
                        events_.erase(events_.begin() + selEvent_);
                        selEvent_ = -1;
                        dirty_ = statsDirty_ = true;
                    }
                    y += 30 + gap;
                    if (ui_.button(half(0), "Unselect")) selEvent_ = -1;
                    if (ui_.button(half(1), "Advanced editor (F6)")) setAdvanced(true);
                    y += 30 + gap;
                } else {
                    heading("New events");
                    ui_.dropdown("evnew", row(), "Event", eventNames_, eventIdx_, 64);
                    const std::string name = eventNames_.empty() ? std::string("Hey!") : eventNames_[size_t(eventIdx_)];
                    drawEventFields(name, eventV1_, eventV2_, "nvf", row);
                    ui_.text("nv1", row(), "Value 1", eventV1_);
                    ui_.text("nv2", row(), "Value 2", eventV2_);
                    drawEventHelp(name, y);
                    if (ui_.button(row(), "Add at the line")) {
                        snapshot();
                        psych::ChartEvent c;
                        c.timeMs = msAtBeat(snapBeat(beatAt(cur_)));
                        c.name = name;
                        c.v1 = eventV1_;
                        c.v2 = eventV2_;
                        events_.push_back(c);
                        sortEvents();
                        selEvent_ = findEvent(c.timeMs, 0.01);
                        dirty_ = statsDirty_ = true;
                    }
                    note("Click the EVENTS lane to add or select one;");
                    note("right click removes it. F6: the advanced editor.");
                }
                break;
            }
            case 4: {  // Charting: playback, sounds, placing and the editor's own settings
                if (ui_.stepper(row(), "Playback rate", playRate_, 0.05, 0.25, 3, "%.2fx") && playing_) app().mixer.setRate(playRate_);
                heading("Tracks");
                auto track = [&](const char* label, double& vol, bool& mute) {
                    const Rectangle r = row();
                    const bool a = ui_.stepper({r.x, r.y, r.width - 96, r.height}, label, vol, 0.1, 0, 1, "%.1f");
                    const bool b = ui_.check({r.x + r.width - 88, r.y, 88, r.height}, "Mute", mute);
                    if (a || b) applyVolumes();
                };
                track("Instrumental", instVol_, muteInst_);
                track("Player voices", voiceVol_, muteVoiceP_);
                track("Opponent voices", voiceVolO_, muteVoiceO_);
                {
                    static const std::vector<std::string> waves = {"Off", "Instrumental", "Player voices", "Opponent voices"};
                    if (ui_.choice(row(), "Waveform", waves, wave_, 128)) saveEditorSettings();
                }
                heading("Sounds");
                {
                    const Rectangle r = row();
                    ui_.check({r.x, r.y, r.width * 0.5f, r.height}, "Hits: player", hitPlayer_);
                    ui_.check({r.x + r.width * 0.5f, r.y, r.width * 0.5f, r.height}, "Hits: opponent", hitOpponent_);
                }
                ui_.stepper(row(), "Player hitsound volume", hitVolPlayer_, 0.05, 0, 1, "%.2f");
                ui_.stepper(row(), "Opponent hitsound volume", hitVolOpponent_, 0.05, 0, 1, "%.2f");
                ui_.check(row(), "Metronome", metronome_);
                if (ui_.stepper(row(), "Metronome volume", metroVol_, 0.05, 0, 1, "%.2f")) saveEditorSettings();
                if (ui_.stepper(row(), "Metronome offset (ms)", metroOffset_, 1, -1000, 1000, "%.0f")) saveEditorSettings();
                heading("Placing");
                ui_.check(row(), "Exact placement (section starts)", exactPlace_);
                double snap = snapIdx_;
                if (ui_.stepper(row(), "Snap (1/N)", snap, 1, 0, double(std::size(kSnaps) - 1), "%.0f")) snapIdx_ = int(snap);
                note(TextFormat("= 1/%d of a bar", kSnaps[snapIdx_]));
                double z = zoom_;
                if (ui_.stepper(row(), "Zoom", z, 0.25, 0.01, 1000, "%.2fx")) zoom_ = float(z);
                if (ui_.check(row(), "Free scroll (the wheel moves smoothly)", freeScroll_)) saveEditorSettings();
                {
                    bool v = view_ & kViewVortex;
                    if (ui_.check(row(), "Vortex: keys 1 to 0 place notes at the line", v)) setView(kViewVortex, v);
                    bool l = view_ & kViewLockEvents;
                    if (ui_.check(row(), "Lock the events lane", l)) setView(kViewLockEvents, l);
                }
                heading("Preview");
                // The preview window (move it by its title bar, resize it by its corner).
                if (ui_.choice(row(), "Preview", {"Off", "Notes only", "Full visuals"}, previewMode_)) savePreview();
                if (previewMode_ != kPreviewOff && ui_.check(row(), "Preview downscroll", previewDown_)) savePreview();
                if (previewMode_ == kPreviewFull && ui_.button(row(), "Reload preview")) reloadFull_ = true;
                heading("View");
                {
                    auto viewCheck = [&](const char* label, unsigned bit) {
                        bool v = view_ & bit;
                        if (ui_.check(row(), label, v)) setView(bit, v);
                    };
                    viewCheck("Snap lines", kViewLines);
                    viewCheck("Note type names on notes", kViewTypes);
                    viewCheck("Notes a second graph (click: go there)", kViewNps);
                    viewCheck("Lil' Buddies (Threadripper)", kViewBuddies);
                    static const std::vector<std::string> grids = {"Psych (cells)", "Lines"};
                    if (ui_.choice(row(), "Grid", grids, grid_, 128)) saveEditorSettings();
                    note(grid_ == 0 ? "A note goes in the cell clicked, its top on the time."
                                    : "A note goes on the nearest line, centred on the time.");
                    static const std::vector<std::string> themes = {"Default", "Light", "Dark", "Custom", "Psych"};
                    if (ui_.choice(row(), "Theme", themes, theme_, 128)) saveEditorSettings();
                    if (theme_ == 3) {
                        static const char* names[3] = {"Lanes", "Camera side", "Background"};
                        for (int i = 0; i < 3; ++i) {
                            std::string hex = TextFormat("%06X", custom_[i] & 0xFFFFFFu);
                            if (ui_.text(TextFormat("theme%d", i), row(), names[i], hex, 128)) {
                                unsigned v = 0;
                                if (std::sscanf(hex.c_str(), "%x", &v) == 1) {
                                    custom_[i] = v & 0xFFFFFFu;
                                    saveEditorSettings();
                                }
                            }
                        }
                        note("Colours as RRGGBB (hexadecimal).");
                    }
                }
                heading("Editor");
                if (ui_.check(row(), "Autosave", autosave_)) saveEditorSettings();
                if (autosave_) {
                    if (ui_.stepper(row(), "Every (minutes)", autosaveMin_, 1, 1, 120, "%.0f")) saveEditorSettings();
                    if (ui_.stepper(row(), "Autosaves kept", autosaveMax_, 1, 1, 100, "%.0f")) saveEditorSettings();
                }
                if (ui_.stepper(row(), "Undo steps", undoMax_, 10, 1, 10000, "%.0f")) saveEditorSettings();
                if (ui_.check(row(), "No warning for unsaved changes", noWarn_)) saveEditorSettings();
                break;
            }
            case 5: {  // Spam: JS Engine's "Note Spamming" tab, on a range (issue #86)
                heading("Note Spamming (as in JS Engine)");
                ui_.check(row(), "Enable EZ Spam Mode", ezMode_);
                auto twoButtons = [&](const char* a, const char* b, double& v, double lo, double hi) {
                    if (ui_.button(half(0), a)) v = clampv(v * 2, lo, hi);
                    if (ui_.button(half(1), b)) v = clampv(v / 2, lo, hi);
                    y += 30 + gap;
                };
                ui_.stepper(row(), "Spam Count", ezCount_, 1, 0, kNoTop, "%.4g");
                twoButtons("x2 Amount", "x0.5 Amount", ezCount_, 0, kNoTop);
                ui_.stepper(row(), "Spam Multiplier", ezMult_, 1, 0, kNoTop, "%.4g");
                twoButtons("x2 SM", "x0.5 SM", ezMult_, 0, kNoTop);
                ui_.stepper(row(), "Spam Scroll Amount", ezScroll_, 1, -kNoTop, kNoTop, "%.0f");
                const double placed = std::max(1.0, std::floor(ezCount_ * ezMult_));
                note(ezMode_ ? TextFormat("Each note placed becomes %s notes, %.4g per step.", fmtCount(Count::fromDouble(placed)).c_str(), ezMult_)
                             : "Placing a note places Spam Count x Spam Multiplier notes when on.");
                y += 4;
                {
                    static const std::vector<std::string> ranges = {"This section", "Sections of the range", "The whole chart"};
                    ui_.choice(row(), "Tools act on", ranges, spamRange_, 128);
                    if (spamRange_ == 1) {
                        const Rectangle r = row();
                        gfx::text(FontId::Ui, "Sections", r.x, r.y + 6, 18, kDim);
                        const double top = std::max(0.0, double(sections_.size()) - 1);
                        ui_.stepper({r.x + 80, r.y, 150, r.height}, "", rangeFrom_, 1, 0, top, "%.0f");
                        gfx::text(FontId::Ui, "to", r.x + 238, r.y + 6, 18, kDim);
                        ui_.stepper({r.x + 262, r.y, r.width - 262, r.height}, "", rangeTo_, 1, 0, top, "%.0f");
                    }
                }
                ui_.stepper(row(), "Stretch Amount", ezStretch_, 1, 0, kNoTop, "%.4g");
                twoButtons("x2 SH", "x0.5 SH", ezStretch_, 0, kNoTop);
                if (ui_.button(row(), "Stretch Notes")) ezStretchNotes();
                ui_.stepper(row(), "Steps to Shift By", ezShift_, 1, -kNoTop, kNoTop, "%.4g");
                if (ui_.button(row(), "Shift Notes")) ezShiftNotes();
                ui_.stepper(row(), "Amount of Duplicates", ezDupes_, 1, 0, kNoTop, "%.0f");
                if (ui_.button(row(), "Duplicate Notes")) ezDuplicateNotes();
                ui_.stepper(row(), "Lanes to shift by", laneShift_, 1, -double(2 * kMaxKeys), double(2 * kMaxKeys), "%.0f");
                ui_.check(row(), "Each side keeps its notes", laneCap_);
                if (ui_.button(row(), "Shift Lanes")) {
                    double a = 0, b = 0;
                    spamSpan(a, b);
                    snapshot();
                    const size_t n = edtools::shiftLanes(notes_, a, b, int(laneShift_), keys_, laneCap_);
                    dirty_ = statsDirty_ = true;
                    flash(TextFormat("Moved %s notes %d lanes", fmtThousands((long long)n).c_str(), int(laneShift_)));
                }
                ui_.stepper(row(), "Closest taps (ms)", unstackMs_, 1, 0, kNoTop, "%.4g");
                if (ui_.button(row(), "Remove Stacked Notes")) {
                    double a = 0, b = 0;
                    spamSpan(a, b);
                    snapshot();
                    const edtools::Unstacked u = edtools::removeStacked(notes_, a, b, unstackMs_);
                    dirty_ = statsDirty_ = true;
                    flash(TextFormat("%s notes removed, %s stacks made single", fmtThousands((long long)u.removed).c_str(),
                                     fmtThousands((long long)u.flattened).c_str()));
                }
                note("Taps closer than that on a lane go; stacks become one note.");
                break;
            }
            case 7: {  // Echo: Threadripper's (issue #86)
                heading("Echo (as in Threadripper)");
                note("The notes again, each copy as long as the last");
                note("one times the ratio, a gap apart.");
                static const std::vector<std::string> sources = {"This section", "Sections of the range"};
                ui_.choice(row(), "Source", sources, echoSource_, 128);
                if (echoSource_ == 1) {
                    const Rectangle r = row();
                    gfx::text(FontId::Ui, "Sections", r.x, r.y + 6, 18, kDim);
                    const double top = std::max(0.0, double(sections_.size()) - 1);
                    ui_.stepper({r.x + 80, r.y, 150, r.height}, "", rangeFrom_, 1, 0, top, "%.0f");
                    gfx::text(FontId::Ui, "to", r.x + 238, r.y + 6, 18, kDim);
                    ui_.stepper({r.x + 262, r.y, r.width - 262, r.height}, "", rangeTo_, 1, 0, top, "%.0f");
                }
                double copies = double(echo_.copies);
                if (ui_.stepper(row(), "Copies", copies, 1, 1, 1e9, "%.0f")) echo_.copies = (long long)copies;
                ui_.stepper(row(), "Ratio", echo_.ratio, 0.05, 0.01, 100, "%.3g");
                ui_.stepper(row(), "Gap (steps)", echo_.gapSteps, 1, 0, kNoTop, "%.4g");
                ui_.stepper(row(), "Length (steps, 0: auto)", echo_.lengthSteps, 1, 0, kNoTop, "%.4g");
                static const std::vector<std::string> lanes = {"Same", "Mirrored", "Mirrored every other", "Shifted"};
                ui_.choice(row(), "Lanes", lanes, echo_.lanes, 128);
                if (echo_.lanes == 3) {
                    double sh = echo_.shift;
                    if (ui_.stepper(row(), "Lanes a copy", sh, 1, -double(2 * kMaxKeys), double(2 * kMaxKeys), "%.0f")) echo_.shift = int(sh);
                    ui_.check(row(), "Within each side", echo_.cap);
                }
                static const std::vector<std::string> sides = {"Same", "Swapped", "Swapped every other"};
                ui_.choice(row(), "Sides", sides, echo_.side, 128);
                static const std::vector<std::string> holds = {"Scaled", "Kept (cut at the next)", "Made taps"};
                ui_.choice(row(), "Holds", holds, echo_.holds, 128);
                ui_.check(row(), "Copies on the snap", echo_.snap);
                ui_.check(row(), "Not where a note already is", echo_.skipTaken);
                {
                    double a = 0, b = 0;
                    echoSpan(a, b);
                    const double stepMs = 15000.0 / bpmAt(a + 0.5);
                    const double len = edtools::echoLength(notes_, a, b, stepMs, echo_.lengthSteps);
                    note(len > 0 ? std::string(TextFormat("Source: %.0f ms; copy 1: %.0f ms", len, len * echo_.ratio)) : std::string("No notes to echo here."));
                }
                if (ui_.button(row(), "Echo")) doEcho();
                if (!echoInfo_.empty()) note(echoInfo_);
                break;
            }
            default: break;
        }
        return false;
    }

    // -------------------------------------------- tools (issue #86) --
    // The sections as the tools see them.
    edtools::Grid grid() {
        if (starts_.size() != sections_.size() + 1) rebuildStarts();
        edtools::Grid g;
        g.start = starts_;
        g.bpm.reserve(sections_.size());
        for (const EdSection& s : sections_) g.bpm.push_back(s.bpm);
        return g;
    }
    // A tool on the section under the line, given where it starts and ends.
    template <class F>
    void sectionTool(const char* what, F f) {
        const int s = sectionAt(cur_);
        section(s + 1);
        const double a = sectionStart(s), b = sectionStart(s + 1);
        snapshot();
        const size_t n = f(a, b);
        dirty_ = statsDirty_ = true;
        flash(TextFormat("%s: %s notes", what, fmtThousands((long long)n).c_str()));
    }
    // Threadripper's Repeat Sections: each section from first to last gets
    // the notes of the one `back` before it.
    void repeatSections(int back, int first, int last) {
        if (back < 1 || first - back < 0 || last < first) {
            flash("No section that far back");
            return;
        }
        section(last + 1);
        snapshot();
        const int flags = repeatCam_ == 0 ? -1 : repeatCam_ == 1 ? 0 : repeatCam_ == 2 ? 1 : 2;
        const bool ok = edtools::repeatSections(notes_, sections_, grid(), back, first, last, keys_, repeatSwap_, flags);
        dirty_ = statsDirty_ = true;
        flash(ok ? std::string(TextFormat("Sections %d to %d filled", first, last)) : std::string("Nothing to repeat"));
    }
    // The notes and events of the sections from `from` to `to` go (as the
    // Section tab's Notes / Events boxes say).
    void clearSectionRange(int from, int to) {
        if (from > to) std::swap(from, to);
        from = std::max(0, from);
        section(to + 1);
        const double a = sectionStart(from) - 0.5, b = sectionStart(to + 1) - 0.5;
        snapshot();
        if (affectNotes_) {
            auto r = notesIn(a, b);
            notes_.erase(std::remove_if(r.first, r.second, [&](const EdNote& n) { return n.t >= a && n.t < b; }), r.second);
        }
        if (affectEvents_)
            events_.erase(std::remove_if(events_.begin(), events_.end(),
                                         [&](const psych::ChartEvent& e) { return e.timeMs >= a && e.timeMs < b; }),
                          events_.end());
        selEvent_ = -1;
        dirty_ = statsDirty_ = true;
        flash(TextFormat("Sections %d to %d cleared", from, to));
    }
    void clearAll(bool notes, bool events) {
        snapshot();
        if (notes) notes_.clear();
        if (events) {
            events_.clear();
            selEvent_ = -1;
        }
        dirty_ = statsDirty_ = true;
    }
    // Where the Spam tab's tools act: [a, b) as the tools take it.
    void spamSpan(double& a, double& b) {
        if (spamRange_ == 2) {
            a = -1;
            b = 1e300;
            return;
        }
        int from = sectionAt(cur_), to = from;
        if (spamRange_ == 1) {
            from = int(std::min(rangeFrom_, rangeTo_));
            to = int(std::max(rangeFrom_, rangeTo_));
        }
        section(to + 1);
        a = sectionStart(from) - 0.5;
        b = sectionStart(to + 1) - 0.5;
    }
    void echoSpan(double& a, double& b) {
        int from = sectionAt(cur_), to = from;
        if (echoSource_ == 1) {
            from = int(std::min(rangeFrom_, rangeTo_));
            to = int(std::max(rangeFrom_, rangeTo_));
        }
        section(to + 1);
        a = sectionStart(from) - 0.5;
        b = sectionStart(to + 1) - 0.5;
    }
    void doEcho() {
        double a = 0, b = 0;
        echoSpan(a, b);
        edtools::EchoOptions o = echo_;
        const double stepMs = 15000.0 / bpmAt(a + 0.5);
        o.snapMs = 60000.0 / bpmAt(a + 0.5) * snapBeats();
        o.snapBase = a + 0.5;
        snapshot();
        const double endMs = std::max(songLength(), sectionStart(int(sections_.size())));
        const edtools::EchoResult r = edtools::echo(notes_, a, b, stepMs, endMs, keys_, o, 5000000);
        dirty_ = statsDirty_ = true;
        if (r.tooMany) echoInfo_ = "Too many: 5,000,000 notes at most an echo";
        else if (r.source == 0) echoInfo_ = "No notes to echo there";
        else
            echoInfo_ = TextFormat("%s notes added%s%s", fmtThousands((long long)r.added).c_str(),
                                   r.skipped ? TextFormat(", %s skipped", fmtThousands((long long)r.skipped).c_str()) : "",
                                   r.hitEnd ? " (to the song's end)" : "");
        flash(echoInfo_);
    }

    // ------------------------------------------------ events (#86, #87) --
    // A number as an event value: "4", "0.015", "-1.5".
    static std::string fieldNum(double v) {
        if (v == std::floor(v) && std::fabs(v) < 1e15) return TextFormat("%.0f", v);
        std::string s = TextFormat("%.6f", v);
        while (!s.empty() && s.back() == '0') s.pop_back();
        if (!s.empty() && s.back() == '.') s.pop_back();
        return s;
    }
    // A built-in event's fields (a list to choose from, a number, a text);
    // a custom event has none (its Value 1 and 2 stay). True on a change.
    template <class Row>
    bool drawEventFields(const std::string& name, std::string& v1, std::string& v2, const char* idp, Row row) {
        size_t n = 0;
        const edtools::EventField* f = edtools::eventFields(name, n);
        bool changed = false;
        for (size_t i = 0; f && i < n; ++i) {
            const edtools::EventField& fd = f[i];
            if (!fd.label || !*fd.label) continue;
            const std::string id = std::string(idp) + std::to_string(i);
            std::string text = edtools::fieldText(fd, v1, v2);
            if (fd.kind == edtools::FieldKind::Choice) {
                std::vector<std::string> opts = edtools::fieldChoices(fd);
                const size_t known = opts.size();
                int idx = edtools::choiceIndex(fd, text.empty() ? std::string(fd.def) : text);
                if (idx < 0) {  // a value of its own: kept, shown last
                    opts.push_back(text);
                    idx = int(known);
                }
                if (ui_.dropdown(id, row(), fd.label, opts, idx, 128) && size_t(idx) < known) {
                    edtools::setFieldText(fd, v1, v2, edtools::choiceValue(fd, size_t(idx)));
                    changed = true;
                }
            } else if (fd.kind == edtools::FieldKind::Text) {
                if (ui_.text(id, row(), fd.label, text, 128)) {
                    edtools::setFieldText(fd, v1, v2, text);
                    changed = true;
                }
            } else {
                const char* src = text.empty() ? fd.def : text.c_str();
                char* end = nullptr;
                double v = std::strtod(src, &end);
                if (end == src) v = 0;
                const double m = std::max(std::fabs(v), std::fabs(std::strtod(fd.def, nullptr)));
                const bool number = fd.kind == edtools::FieldKind::Number;
                const double step = fd.kind == edtools::FieldKind::EndStep ? 1
                                    : fd.kind == edtools::FieldKind::Seconds ? 0.1
                                    : m >= 100 ? 10 : m >= 2 ? 1 : m >= 0.2 ? 0.1 : m > 0 ? 0.005 : 1;
                if (ui_.stepper(row(), fd.label, v, step, number ? -kNoTop : 0, kNoTop, "%.6g")) {
                    edtools::setFieldText(fd, v1, v2, fieldNum(v));
                    changed = true;
                }
            }
        }
        return changed;
    }
    // Where an event ends (its seconds, or the step it lasts to); its own time for one with no length.
    double eventEndMs(const psych::ChartEvent& e) {
        const edtools::EventField* f = durField(e.name);
        if (!f) return e.timeMs;
        const std::string t = edtools::fieldText(*f, e.v1, e.v2);
        const char* src = t.empty() ? f->def : t.c_str();
        const double v = std::strtod(src, nullptr);
        if (!std::isfinite(v)) return e.timeMs;
        if (f->kind == edtools::FieldKind::EndStep) return std::max(e.timeMs, msAtBeat(v / 4.0));
        if (f->kind == edtools::FieldKind::Steps) return msAtBeat(beatAt(e.timeMs) + std::max(0.0, v) / 4.0);
        return e.timeMs + std::max(0.0, v) * 1000.0;
    }
    // ---------------------------------------------- lengths (issue #102) --
    // The field holding an event's length: a built-in event's own; for any
    // other, the value the chart says (ghEventLengths), else the one its
    // description calls a duration. nullptr: it happens at once.
    const edtools::EventField* durField(const std::string& name) {
        if (const edtools::EventField* f = edtools::durationField(name)) return f;
        size_t n = 0;
        if (edtools::eventFields(name, n)) return nullptr;  // a built-in event with no length
        auto it = lenCache_.find(name);
        if (it == lenCache_.end()) {
            const std::string code = lengthCode(name);
            std::optional<edtools::EventField> f;
            if (code.size() == 3) {
                const bool steps = code[2] == 't';
                f = edtools::EventField{steps ? "Steps" : "Seconds", uint8_t(code[1] - '0'), 0,
                                        steps ? edtools::FieldKind::Steps : edtools::FieldKind::Seconds, nullptr, "", true};
            }
            it = lenCache_.emplace(name, f).first;
        }
        return it->second ? &*it->second : nullptr;
    }
    // Which value of a custom event is its length ("v1s", "v2t"...; "-" none):
    // the chart's choice, else its description's.
    std::string describedCode(const std::string& name) const {
        const auto h = eventHelp_.find(name);
        return h == eventHelp_.end() ? std::string() : edtools::describedLength(h->second);
    }
    std::string lengthCode(const std::string& name) const {
        const std::string c = edtools::eventLengthCode(songExtras_, name);
        return c.empty() ? describedCode(name) : c;
    }
    // A length written into its field. A custom event's is the text before
    // the first comma of its value, the rest of the value kept as it was.
    void writeLength(psych::ChartEvent& e, const edtools::EventField& f, const std::string& text) {
        if (edtools::durationField(e.name)) {
            edtools::setFieldText(f, e.v1, e.v2, text);
            return;
        }
        std::string& v = f.value == 2 ? e.v2 : e.v1;
        const size_t comma = v.find(',');
        v = comma == std::string::npos ? text : text + v.substr(comma);
    }
    // The selected event was edited (a field, a value typed): edits of it
    // close together are one undo step, not one a key.
    void eventEdited(const psych::ChartEvent& before) {
        if (selEvent_ < 0 || selEvent_ >= long(events_.size())) return;
        const double now = app().now;
        if (selEvent_ != lastEdited_ || now - lastEditAt_ > 1.5) {
            const psych::ChartEvent after = events_[size_t(selEvent_)];
            events_[size_t(selEvent_)] = before;
            snapshot();
            events_[size_t(selEvent_)] = after;
        } else {
            edited();
        }
        lastEdited_ = selEvent_;
        lastEditAt_ = now;
        dirty_ = statsDirty_ = true;
    }
    // An event to a new time, kept in order (the selection follows it).
    void moveEvent(long idx, double t) {
        if (idx < 0 || idx >= long(events_.size())) return;
        psych::ChartEvent e = events_[size_t(idx)];
        events_.erase(events_.begin() + idx);
        e.timeMs = std::max(0.0, t);
        const auto at = std::upper_bound(events_.begin(), events_.end(), e.timeMs,
                                         [](double v, const psych::ChartEvent& x) { return v < x.timeMs; });
        if (selEvent_ == idx) selEvent_ = long(at - events_.begin());
        events_.insert(at, e);
        dirty_ = statsDirty_ = true;
    }

    // ------------------------------------------- song data (issue #86) --
    void dataEdited() {
        dirty_ = statsDirty_ = true;
        edited();  // the full preview plays what will be saved
    }
    // Psych 1.0's audio offset: the chart's time is the audio's plus this.
    double songOffset() const { return edtools::extraNum(songExtras_, "offset"); }

    // ------------------------------------------ editor settings (#86) --
    enum ViewBits : unsigned { kViewLines = 1, kViewTypes = 2, kViewNps = 4, kViewBuddies = 8, kViewLockEvents = 16, kViewVortex = 32 };
    void setView(unsigned bit, bool on) {
        view_ = on ? (view_ | bit) : (view_ & ~bit);
        saveEditorSettings();
    }
    void loadEditorSettings() {
        const Settings& s = app().settings;
        autosave_ = s.editorAutosave;
        autosaveMin_ = s.editorAutosaveMin;
        autosaveMax_ = s.editorAutosaveMax;
        theme_ = s.editorTheme;
        for (int i = 0; i < 3; ++i) custom_[i] = s.editorCustom[i];
        grid_ = s.editorGrid;
        view_ = s.editorView;
        wave_ = s.editorWave;
        freeScroll_ = s.editorFreeScroll;
        noWarn_ = s.editorNoWarn;
        undoMax_ = s.editorUndo;
        metroVol_ = s.editorMetroVol;
        metroOffset_ = s.editorMetroOffset;
    }
    void saveEditorSettings() {
        Settings& s = app().settings;
        s.editorAutosave = autosave_;
        s.editorAutosaveMin = int(autosaveMin_);
        s.editorAutosaveMax = int(autosaveMax_);
        s.editorTheme = theme_;
        for (int i = 0; i < 3; ++i) s.editorCustom[i] = custom_[i];
        s.editorGrid = grid_;
        s.editorView = view_;
        s.editorWave = wave_;
        s.editorFreeScroll = freeScroll_;
        s.editorNoWarn = noWarn_;
        s.editorUndo = int(undoMax_);
        s.editorMetroVol = float(metroVol_);
        s.editorMetroOffset = float(metroOffset_);
        app().saveSettings();
    }
    // The grid's colours: Default, Light, Dark, the player's own or Psych's.
    // `cell` darkens (or lightens) every other cell of the Psych grid; `light`:
    // light cells, so what is written on them is dark.
    struct Theme {
        Color bg, off, on, gf, events, beat, snap, line, ink;
        Color cell = {255, 255, 255, 12};
        bool light = false;
    };
    Theme theme() const {
        auto rgb = [](unsigned v) { return Color{(unsigned char)(v >> 16), (unsigned char)(v >> 8), (unsigned char)v, 255}; };
        auto mix = [](Color a, Color b, float t) {
            return Color{(unsigned char)(a.r + (b.r - a.r) * t), (unsigned char)(a.g + (b.g - a.g) * t), (unsigned char)(a.b + (b.b - a.b) * t), 255};
        };
        switch (theme_) {
            case 1:
                return {{214, 210, 226, 255}, {188, 182, 208, 255}, {230, 224, 244, 255}, {238, 212, 226, 255}, {198, 192, 216, 255},
                        {90, 70, 130, 150}, {90, 70, 130, 70}, {120, 100, 160, 170}, {40, 30, 60, 255}, {40, 20, 80, 16}, true};
            case 4:  // Psych's: its grey checkerboard (E7E6E6 / D9D5D5), the camera's side the lighter one
                return {{34, 34, 34, 255}, {200, 198, 198, 255}, {231, 230, 230, 255}, {236, 214, 226, 255}, {205, 203, 214, 255},
                        {40, 40, 40, 150}, {40, 40, 40, 60}, {60, 60, 60, 140}, {235, 235, 235, 255}, {30, 20, 20, 16}, true};
            case 2:
                return {{4, 4, 6, 255}, {12, 12, 16, 255}, {24, 24, 32, 255}, {34, 22, 30, 255}, {8, 8, 12, 255},
                        {90, 90, 110, 140}, {60, 60, 76, 70}, {56, 56, 70, 160}, {220, 220, 230, 255}};
            case 3: {
                const Color off = rgb(custom_[0]), on = rgb(custom_[1]), bg = rgb(custom_[2]);
                const bool light = int(bg.r) + bg.g + bg.b > 384;
                const Color ink = light ? Color{30, 24, 40, 255} : Color{232, 226, 246, 255};
                const bool lightCells = int(on.r) + on.g + on.b > 384;
                return {bg, off, on, mix(on, Color{200, 90, 140, 255}, 0.25f), mix(bg, off, 0.5f),
                        Color{ink.r, ink.g, ink.b, 120}, Color{ink.r, ink.g, ink.b, 50}, Color{ink.r, ink.g, ink.b, 110}, ink,
                        lightCells ? Color{0, 0, 0, 16} : Color{255, 255, 255, 12}, lightCells};
            }
            default:
                return {{14, 10, 22, 255}, {28, 22, 40, 255}, {44, 34, 66, 255}, {54, 40, 52, 255}, {24, 18, 34, 255},
                        {110, 90, 150, 140}, {80, 66, 110, 70}, {70, 58, 96, 160}, {255, 255, 255, 255}};
        }
    }

    // ------------------------------------------- menu bar (issue #86) --
    // Psych 1.0's File, Edit and View menus, top left over the info box.
    // The menu bar: top left, right of the FPS counter when it shows there
    // (in this picture's units), else under it.
    Rectangle menuBar() const {
        Rectangle bar{8, 5, 231, 30};
        const Rectangle p = app().fpsPanelRect();
        if (p.width <= 0) return bar;
        const float s = std::max(0.01f, gfx::canvasScale());
        const Vector2 o = gfx::canvasOrigin();
        const Rectangle c{(p.x - o.x) / s, (p.y - o.y) / s, p.width / s, p.height / s};
        if (!CheckCollisionRecs(c, bar)) return bar;
        const float x = c.x + c.width + 4, right = bar.x + bar.width;
        if (right - x >= 3 * 50 + 6) return {x, bar.y, right - x, bar.height};
        bar.y = c.y + c.height + 2;
        return bar;
    }
    void drawMenus() {
        const Rectangle bar = menuBar();
        const float y = bar.y, mw = (bar.width - 6) / 3, mh = bar.height, x0 = bar.x;
        auto tick = [](bool on, const std::string& s) { return std::string(on ? "[x] " : "[ ] ") + s; };
        static const char* waves[] = {"Off", "Instrumental", "Player voices", "Opponent voices"};
        static const char* themes[] = {"Default", "Light", "Dark", "Custom", "Psych"};
        static const char* previews[] = {"Off", "Notes only", "Full visuals"};
        enum { F_New, F_S1, F_Open, F_Auto, F_Events, F_S2, F_Save, F_Play, F_ExpEvents, F_ExpVSlice, F_S3, F_Audio, F_Chart, F_S4, F_Exit };
        const int f = ui_.menu("m:file", {x0, y, mw, mh}, "File",
                               {"New chart", "-", "Open chart...", "Open autosave...", "Open events...", "-", "Save\tCtrl+S",
                                "Save and play\tENTER", "Export events.json", "Export as V-Slice", "-", "Reload audio", "Reload chart", "-",
                                "Exit\tESC"},
                               290);
        switch (f) {
            case F_New: newChart(); break;
            case F_Open:
                if (confirmDiscard("Open chart"))
                    startPick(kPickChart, "A chart (Psych, JS Engine, V-Slice, God's Hand...)", "*.json;*.ghc;*.ghn;*.ghb;*.ghac;*.bin;*.thr;*.raid");
                break;
            case F_Auto: listAutosaves(); break;
            case F_Events: startPick(kPickEvents, "Events (events.json or a chart)", "*.json"); break;
            case F_Save: save(false); break;
            case F_Play:
                if (save(true)) return;
                break;
            case F_ExpEvents: exportEvents(); break;
            case F_ExpVSlice: exportVSlice(); break;
            case F_Audio: reloadAudio(); break;
            case F_Chart: reloadChart(); break;
            case F_Exit: leave(); break;
            default: break;
        }
        enum { E_Undo, E_Redo, E_S1, E_Copy, E_Cut, E_Paste, E_CopySec, E_PasteSec, E_S2, E_SelSec, E_SelAll, E_Unsel, E_Del, E_S3, E_Mirror,
               E_Swap, E_Duet, E_S4, E_ClearSec, E_ClearNotes, E_ClearEvents };
        const int e = ui_.menu("m:edit", {x0 + mw + 3, y, mw, mh}, "Edit",
                               {"Undo\tCtrl+Z", "Redo\tCtrl+Y", "-", "Copy\tCtrl+C", "Cut\tCtrl+X", "Paste\tCtrl+V", "Copy the section",
                                "Paste on the section", "-",
                                "Select the section\tCtrl+A", "Select every note", "Unselect", "Delete the selected\tDEL", "-",
                                "Mirror lanes\tM", "Swap sides", "Duet (both sides)", "-", "Clear the section", "Clear every note",
                                "Clear every event"},
                               290);
        switch (e) {
            case E_Undo: undo(); break;
            case E_Redo: redo(); break;
            case E_Copy: copySelectionOrSection(); break;
            case E_Cut: cutSelectionOrSection(); break;
            case E_Paste: paste(); break;
            case E_CopySec: copySection(); break;
            case E_PasteSec: pasteSection(); break;
            case E_SelSec: selectSection(); break;
            case E_SelAll:
                for (EdNote& n : notes_) n.sel = true;
                userSel_ = true;
                statsDirty_ = true;
                break;
            case E_Unsel: clearSelection(); break;
            case E_Del: deleteSelection(); break;
            case E_Mirror: mirror(); break;
            case E_Swap: swapSides(); break;
            case E_Duet: sectionTool("Duet", [&](double a, double b) { return edtools::duet(notes_, a - 0.5, b - 0.5, keys_); }); break;
            case E_ClearSec: clearSection(affectNotes_, affectEvents_); break;
            case E_ClearNotes: clearAll(true, false); break;
            case E_ClearEvents: clearAll(false, true); break;
            default: break;
        }
        enum { V_In, V_Out, V_S1, V_Lines, V_Types, V_Nps, V_Buddies, V_S2, V_Wave, V_Theme, V_Grid, V_Preview, V_S3, V_Help, V_Adv };
        const int v = ui_.menu("m:view", {x0 + 2 * (mw + 3), y, mw, mh}, "View",
                               {"Zoom in\tX", "Zoom out\tZ", "-", tick(view_ & kViewLines, "Snap lines"),
                                tick(view_ & kViewTypes, "Note type names"), tick(view_ & kViewNps, "Notes a second graph"),
                                tick(view_ & kViewBuddies, "Lil' Buddies"), "-", std::string("Waveform: ") + waves[wave_ & 3],
                                std::string("Theme: ") + themes[std::clamp(theme_, 0, 4)], std::string("Grid: ") + (grid_ ? "Lines" : "Psych (cells)"),
                                std::string("Preview: ") + previews[std::clamp(previewMode_, 0, 2)],
                                "-", "Keys and mouse\tF1", "Advanced editor\tF6"},
                               290);
        switch (v) {
            case V_In: zoom_ = std::min(1000.0f, zoom_ * 1.25f); break;
            case V_Out: zoom_ = std::max(0.01f, zoom_ / 1.25f); break;
            case V_Lines: setView(kViewLines, !(view_ & kViewLines)); break;
            case V_Types: setView(kViewTypes, !(view_ & kViewTypes)); break;
            case V_Nps: setView(kViewNps, !(view_ & kViewNps)); break;
            case V_Buddies: setView(kViewBuddies, !(view_ & kViewBuddies)); break;
            case V_Wave:
                wave_ = (wave_ + 1) % 4;
                saveEditorSettings();
                break;
            case V_Theme:
                theme_ = (theme_ + 1) % 5;
                saveEditorSettings();
                break;
            case V_Grid:
                grid_ = grid_ ? 0 : 1;
                saveEditorSettings();
                break;
            case V_Preview:
                previewMode_ = (previewMode_ + 1) % 3;
                savePreview();
                break;
            case V_Help: help_ = !help_; break;
            case V_Adv: setAdvanced(!advanced_); break;
            default: break;
        }
        if (const int k = ui_.listPicked("autosaves"); k >= 0 && size_t(k) < autosaveFiles_.size()) openChartFile(autosaveFiles_[size_t(k)]);
    }

    // An action that drops unsaved changes asks twice (the second time within 4 seconds).
    bool confirmDiscard(const std::string& what) {
        const double now = app().now;
        if (!dirty_ || (armedWhat_ == what && now - armedAt_ < 4.0)) {
            armedWhat_.clear();
            return true;
        }
        armedWhat_ = what;
        armedAt_ = now;
        flash("Unsaved changes: " + what + " again to go on without them");
        return false;
    }
    void leave() {
        if (!noWarn_ && !confirmDiscard("Exit")) return;
        stopPlay();
        app().change(makeFreeplay());
    }
    // The system's file picker (a phone's answers later, in update).
    void startPick(int kind, const char* what, const char* filter) {
        pickKind_ = kind;
        if (platform::touchFirst()) {
            platform::resetImport();
            flpPicking_ = true;
        }
        pendingFlp_ = platform::pickFiles(what, filter);
    }
    // Psych 1.0's New: no notes, no events, one section at the song's tempo (Ctrl+Z brings it all back).
    void newChart() {
        if (!confirmDiscard("New chart")) return;
        stopPlay();
        snapshot();
        const double bpm = sections_.empty() ? 120 : sections_[0].bpm;
        notes_.clear();
        events_.clear();
        selEvent_ = -1;
        sections_.assign(1, EdSection{});
        sections_[0].bpm = bpm;
        rebuildStarts();
        cur_ = 0;
        dirty_ = statsDirty_ = true;
        flash("New chart (Ctrl+Z brings the old one back)");
    }
    // A chart from anywhere, in place of this one (the song's audio stays):
    // saving writes it as this song's chart. V-Slice's: its metadata beside it.
    void openChartFile(const std::string& path) {
        Chart c;
        std::string err, meta;
        const std::string low = toLower(path);
        if (const size_t at = low.rfind("-chart.json"); at != std::string::npos && at + 11 == low.size())
            readTextFile(path.substr(0, at) + "-metadata.json", meta);
        bool ok = false;
        for (const std::string& d : {diff_, toLower(diff_), std::string("normal"), std::string("hard"), std::string("easy")}) {
            c = Chart{};
            err.clear();
            if ((ok = loadChartFile(path, d, c, err, meta, 0, true))) break;
            if (meta.empty()) break;  // only V-Slice's charts hold other difficulties
        }
        if (!ok) {
            flash("Cannot open that chart: " + err);
            return;
        }
        stopPlay();
        adoptChart(c, inst_ ? double(inst_->frames()) * 1000.0 / Mixer::kRate : 0.0);
        undo_.clear();
        redo_.clear();
        dirty_ = statsDirty_ = true;
        edited();
        flash("Opened " + pathStr(toPath(path).filename()) + ": saving makes it this song's chart");
    }
    // Psych's Load Events: the events of an events.json (or any chart) in place of these.
    void openEventsFile(const std::string& path) {
        Chart c;
        std::string err;
        if (!loadChartFile(path, diff_, c, err, {}, 0, true)) {
            flash("Cannot open those events: " + err);
            return;
        }
        snapshot();
        events_ = c.events;
        sortEvents();
        selEvent_ = -1;
        scanNames(c);
        dirty_ = statsDirty_ = true;
        flash(TextFormat("%d events opened", int(events_.size())));
    }
    // Exports go to the user folder: exports/<song>/.
    std::string exportDir() {
        const std::string key = songPathName(entry_ && !entry_->songKey.empty() ? entry_->songKey : title_);
        const std::string dir = app().userDir + "exports/" + key + "/";
        std::error_code ec;
        fs::create_directories(toPath(dir), ec);
        return dir;
    }
    void exportEvents() {
        const std::string file = exportDir() + "events.json";
        if (writeText(toPath(file), "{\"song\": {\n  \"events\": " + eventsJson() + ",\n  \"notes\": []\n}}\n")) flash("Events written to " + file);
        else flash("Cannot write " + file);
    }
    // Friday Night Funkin' 0.5+ (V-Slice): this difficulty as its chart and metadata files.
    void exportVSlice() {
        edtools::VSliceSong s;
        s.title = title_;
        s.artist = edtools::extraText(songExtras_, "artist");
        s.player = player_;
        s.opponent = opponent_;
        s.gf = gf_;
        s.stage = stage_;
        s.difficulty = toLower(diff_.empty() ? std::string("normal") : diff_);
        s.generatedBy = "Pulseforge Rewrite " GH_VERSION;
        s.speed = speed_;
        s.keys = keys_;
        const edtools::VSliceOut o = edtools::vslice(s, notes_, typeNames_, sections_, grid(), events_);
        if (!o.error.empty()) {
            flash("V-Slice: " + o.error);
            return;
        }
        const std::string dir = exportDir(), key = songPathName(title_.empty() ? std::string("song") : title_);
        const bool ok = writeText(toPath(dir + key + "-chart.json"), o.chart) && writeText(toPath(dir + key + "-metadata.json"), o.metadata);
        if (!ok) {
            flash("Cannot write the V-Slice files in " + dir);
            return;
        }
        flash(TextFormat("V-Slice: %s notes, %s events%s, in %s", fmtThousands((long long)o.notes).c_str(),
                         fmtThousands((long long)o.events).c_str(),
                         o.dropped ? TextFormat(" (%s it has no way to show left out)", fmtThousands((long long)o.dropped).c_str()) : "",
                         dir.c_str()));
    }

    // -------------------------------------------- autosave (issue #86) --
    std::string autosaveDir() const { return app().userDir + "autosaves/"; }
    std::string autosaveKey() const {
        return songPathName(entry_ && !entry_->songKey.empty() ? entry_->songKey : title_) + "-" + songPathName(diff_.empty() ? std::string("normal") : diff_);
    }
    // This song's autosaves, the newest first.
    std::vector<std::string> autosaves() const {
        std::vector<std::string> out;
        std::error_code ec;
        const std::string prefix = autosaveKey() + "_";
        for (const auto& f : fs::directory_iterator(toPath(autosaveDir()), ec)) {
            const std::string name = pathStr(f.path().filename());
            if (name.rfind(prefix, 0) == 0 && endsWithI(name, ".json")) out.push_back(pathStr(f.path()));
        }
        std::sort(out.begin(), out.end(), std::greater<>());
        return out;
    }
    void listAutosaves() {
        if (!confirmDiscard("Open autosave")) return;
        autosaveFiles_ = autosaves();
        if (autosaveFiles_.empty()) {
            flash("No autosave of this chart yet");
            return;
        }
        std::vector<std::string> names;
        for (const std::string& f : autosaveFiles_) {
            std::string n = pathStr(toPath(f).stem());
            if (const size_t u = n.rfind('_'); u != std::string::npos) n = n.substr(u + 1);  // 20261206-221500
            if (n.size() == 15) n = n.substr(0, 4) + "-" + n.substr(4, 2) + "-" + n.substr(6, 2) + "  " + n.substr(9, 2) + ":" + n.substr(11, 2) + ":" + n.substr(13, 2);
            names.push_back(n);
        }
        ui_.openList("autosaves", {8, 40, 290, 0}, names, false);
    }
    // Every few minutes (Charting tab), unsaved changes go to an autosave:
    // not while playing, nor a chart too big to write out as JSON quickly.
    void autosaveTick() {
        const double now = app().now;
        if (!autosave_ || !dirty_ || playing_) return;
        if (autosaveAt_ <= 0 || autosaveAt_ > now + autosaveMin_ * 60) autosaveAt_ = now + autosaveMin_ * 60;
        if (now < autosaveAt_) return;
        autosaveAt_ = now + autosaveMin_ * 60;
        if (notes_.size() > 2000000 || !bigStacks_.empty()) return;
        // A stack is written note by note: the bound is on the notes the
        // JSON lists, not on its cells (a stack of a billion is a billion).
        uint64_t listed = 0;
        for (const EdNote& n : notes_)
            if (n.stack == 0 || (listed += n.stack) > 2000000) return;
        std::error_code ec;
        fs::create_directories(toPath(autosaveDir()), ec);
        const std::time_t tt = std::time(nullptr);
        char stamp[32] = "0";
        if (const std::tm* lt = std::localtime(&tt)) std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", lt);
        const std::string file = autosaveDir() + autosaveKey() + "_" + stamp + ".json";
        if (!writeText(toPath(file), buildJson(true))) return;
        const std::vector<std::string> all = autosaves();
        for (size_t i = size_t(std::max(1.0, autosaveMax_)); i < all.size(); ++i) fs::remove(toPath(all[i]), ec);
        flash("Autosaved");
    }

    // ------------------------------------------------- views (issue #86) --
    // The left column: the info box, then the notes-a-second graph and the
    // Lil' Buddies under it.
    float infoBottom() const { return app().touchMode ? 424.0f : 270.0f; }
    Rectangle npsBox() const { return {8, infoBottom() + 6, 232, 78}; }
    Rectangle buddyBox() const { return {8, infoBottom() + 6 + ((view_ & kViewNps) ? 84.0f : 0.0f), 232, 92}; }

    // A track's waveform (Charting tab, Psych's): its peaks worked out on a
    // thread of their own (a streamed song is decoded again from its file).
    // A track's waveform (0 the instrumental, 1 the player's voices, 2 the
    // opponent's), worked out in the background: its peaks, and its samples
    // whole (a streamed track decoded for this; kept up to 128 MB of them),
    // which the advanced editor's timeline draws one by one zoomed in.
    struct Wave {
        edtools::Peaks peaks;
        PcmPtr pcm;
    };
    const Wave* waveFor(size_t t) {
        const PcmPtr& p = t == 0 ? inst_ : t == 1 ? voiceP_ : voiceO_;
        if (!p || t > 2) return nullptr;
        if (waveJobs_[t].valid()) {
            if (waveJobs_[t].wait_for(std::chrono::seconds(0)) != std::future_status::ready) return nullptr;
            waves_[t] = waveJobs_[t].get();
        } else if (waveOf_[t] != p.get()) {
            waveOf_[t] = p.get();
            waves_[t] = {};
            PcmPtr keep = p;
            waveJobs_[t] = std::async(std::launch::async, [keep] {
                Wave w;
                if (!keep->stream) {
                    w.peaks = edtools::makePeaks(keep->data.data(), keep->frames(), keep->channels);
                    w.pcm = keep;
                    return w;
                }
                // Decoded whole for this: songs up to 512 MB of samples (about 50 minutes).
                const size_t bytes = keep->frames() * size_t(std::max(1, keep->channels)) * 2;
                if (bytes > (size_t(512) << 20)) return w;
                auto whole = std::make_shared<Pcm>();
                std::string err;
                if (!decodeAudioFile(keep->stream->path, *whole, err, size_t(512) << 20)) return w;
                w.peaks = edtools::makePeaks(whole->data.data(), whole->frames(), whole->channels);
                if (whole->data.size() * 2 <= (size_t(128) << 20)) w.pcm = std::move(whole);
                return w;
            });
            return nullptr;
        }
        return waves_[t].peaks.lo.empty() ? nullptr : &waves_[t];
    }
    const edtools::Peaks* wavePeaks() {
        if (wave_ <= 0 || wave_ > 3) return nullptr;
        const Wave* w = waveFor(size_t(wave_ - 1));
        return w ? &w->peaks : nullptr;
    }
    // Along the lanes of its track (all of them for the instrumental, a side for voices).
    void drawWaveform(float x0, float lw, float ly, float pp) {
        const edtools::Peaks* pk = wavePeaks();
        if (!pk) return;
        const int t = wave_ - 1;
        const float left = t == 1 ? x0 + lw * float(keys_) : x0;
        const float width = t == 0 ? lw * float(2 * keys_) : lw * float(keys_);
        const float cx = left + width * 0.5f, half = width * 0.48f;
        const double off = songOffset(), binMs = double(pk->binFrames) * 1000.0 / Mixer::kRate;
        const long long nb = (long long)pk->lo.size();
        const Color c = t == 0 ? Color{120, 200, 255, 80} : t == 1 ? Color{120, 255, 170, 80} : Color{255, 140, 170, 80};
        for (float y = 40; y < gfx::H; y += 1) {
            const double ta = cur_ + (y - ly) / pp - off, tb = cur_ + (y + 1 - ly) / pp - off;  // the audio under this row
            if (tb < 0) continue;
            const long long ba = (long long)std::floor(std::max(0.0, ta) / binMs);
            if (ba >= nb) break;
            const long long bb = std::min(nb - 1, std::max(ba, (long long)std::floor(tb / binMs)));
            int lo = 127, hi = -127;
            for (long long b = ba; b <= bb; ++b) {
                lo = std::min<int>(lo, pk->lo[size_t(b)]);
                hi = std::max<int>(hi, pk->hi[size_t(b)]);
            }
            if (hi < lo) continue;
            const float xa = cx + half * float(lo) / 127.0f, xb = cx + half * float(hi) / 127.0f;
            DrawRectangleRec({xa, y, std::max(1.0f, xb - xa), 1.0f}, c);
        }
    }

    // Threadripper's NPS graph: each side's notes a second over the song;
    // a click goes there. Worked out again a moment after the notes change.
    void drawNpsGraph() {
        const Rectangle box = npsBox();
        const double now = app().now;
        if ((npsGen_ != editGen_ || npsCount_ != notes_.size()) && now - npsAt_ > 0.75) {
            npsAt_ = now;
            npsGen_ = editGen_;
            npsCount_ = notes_.size();
            npsEnd_ = std::max(1000.0, songLength());
            nps_ = edtools::npsGraph(notes_, keys_, npsEnd_, std::max(50.0, npsEnd_ / 460.0));
        }
        DrawRectangleRounded(box, 0.08f, 6, kPanel);
        const Rectangle g{box.x + 6, box.y + 20, box.width - 12, box.height - 26};
        {  // the peak as counts are written (issue #104), smaller when it is long
            const std::string t = "Notes a second: peak " + fmtCount(Count::fromDouble(std::floor(nps_.peak)));
            float size = 14;
            while (size > 9 && gfx::measure(FontId::Ui, t, size).x > box.width - 16) size -= 1;
            gfx::text(FontId::Ui, gfx::measure(FontId::Ui, t, size).x > box.width - 16
                                      ? "Notes a second: peak " + shortCount(Count::fromDouble(std::floor(nps_.peak))) : t,
                      box.x + 8, box.y + 3, size, kDim);
        }
        const size_t n = std::max(nps_.player.size(), nps_.opponent.size());
        if (n > 0 && nps_.peak > 0) {
            const float peak = nps_.peak;
            auto curve = [&](const std::vector<float>& v, Color c) {
                const int cols = int(g.width);
                for (int x = 0; x < cols; ++x) {
                    const size_t a = size_t(double(x) / cols * double(v.size())), b = std::max(a + 1, size_t(double(x + 1) / cols * double(v.size())));
                    float m = 0;
                    for (size_t i = a; i < b && i < v.size(); ++i) m = std::max(m, v[i]);
                    const float h = g.height * std::min(1.0f, m / peak);
                    if (h > 0.5f) DrawRectangleRec({g.x + float(x), g.y + g.height - h, 1, h}, c);
                }
            };
            curve(nps_.opponent, Color{255, 120, 170, 150});
            curve(nps_.player, Color{110, 210, 255, 150});
        }
        const float px = g.x + g.width * float(std::clamp(cur_ / npsEnd_, 0.0, 1.0));
        DrawRectangleRec({px - 1, g.y - 2, 2, g.height + 4}, kAccent);
        if (ui_.click && !ui_.used && ui_.hover(box)) {
            if (playing_) stopPlay();
            cur_ = std::clamp(double(ui_.mouse.x - g.x) / g.width, 0.0, 1.0) * npsEnd_;
            ui_.used = true;
        }
    }

    // Threadripper's Lil' Buddies: the two singers (their health icons)
    // leaning the way of each note of theirs that passes the line, and
    // bobbing on the beats while the song plays.
    struct Buddy {
        Texture2D tex{};
        int frames = 1;
        std::string name;
        std::future<Image> job;
        double singAt = -10;
        int dir = 0;
    };
    void updateBuddy(Buddy& b, const std::string& who) {
        if (b.job.valid()) {
            if (b.job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
            Image img = b.job.get();
            if (b.tex.id) UnloadTexture(b.tex);
            b.tex = {};
            if (img.data) {
                b.tex = LoadTextureFromImage(img);
                SetTextureFilter(b.tex, TEXTURE_FILTER_BILINEAR);
                b.frames = std::max(1, int(std::lround(double(img.width) / std::max(1, img.height))));
                UnloadImage(img);
            }
        }
        if (b.name == who || !entry_) return;
        b.name = who;
        const SongEntry copy = *entry_;
        const std::vector<std::string> shared = app().library.sharedAssetRootsFor(copy);
        b.job = std::async(std::launch::async, [copy, shared, who] {
            Image img{};
            const std::string f = findCharacterIcon(copy, shared, who);
            std::string bytes;
            if (!f.empty() && scene::readFile(f, bytes))
                img = LoadImageFromMemory(".png", reinterpret_cast<const unsigned char*>(bytes.data()), int(bytes.size()));
            return img;
        });
    }
    // The singers at the editor's time: Change Character events before it change them.
    void buddyNames(std::string& opp, std::string& player) {
        opp = opponent_;
        player = player_;
        for (const psych::ChartEvent& e : events_) {
            if (e.timeMs > cur_) break;
            if (e.name != "Change Character" || trim(e.v2).empty()) continue;
            const std::string w = toLower(trim(e.v1));
            if (w == "dad" || w == "opponent" || w == "1") opp = trim(e.v2);
            else if (w == "bf" || w == "boyfriend" || w == "0" || w.empty()) player = trim(e.v2);
        }
    }
    void buddiesSing(double from, double to) {
        if (!(view_ & kViewBuddies) || to <= from) return;
        auto lo = std::upper_bound(notes_.begin(), notes_.end(), from, [](double v, const EdNote& n) { return v < n.t; });
        auto hi = std::upper_bound(lo, notes_.end(), to, [](double v, const EdNote& n) { return v < n.t; });
        bool done[2] = {false, false};
        for (auto it = hi; it != lo && !(done[0] && done[1]);) {
            --it;
            if (it->col >= 2 * keys_) continue;
            const int side = it->col >= keys_ ? 1 : 0;
            if (done[side]) continue;
            done[side] = true;
            buddies_[side].singAt = app().now;
            buddies_[side].dir = gfx::laneDir(keys_, it->col % keys_);
        }
    }
    void drawBuddies() {
        const Rectangle box = buddyBox();
        std::string opp, player;
        buddyNames(opp, player);
        updateBuddy(buddies_[0], opp);
        updateBuddy(buddies_[1], player);
        DrawRectangleRounded(box, 0.08f, 6, kPanel);
        const double beat = beatAt(cur_), frac = beat - std::floor(beat);
        const float bob = playing_ ? 1.0f + 0.16f * float(std::max(0.0, 1.0 - frac * 4.0)) : 1.0f;
        for (int side = 0; side < 2; ++side) {
            const Buddy& b = buddies_[side];
            const float cx = box.x + box.width * (side ? 0.75f : 0.25f), cy = box.y + 38;
            const float k = float(std::max(0.0, 1.0 - (app().now - b.singAt) / 0.3));
            static const float dx[] = {-1, 0, 0, 1, 0}, dy[] = {0, 1, -1, 0, 0};
            const int d = std::clamp(b.dir, 0, 4);
            const Vector2 c{cx + dx[d] * 9 * k, cy + dy[d] * 9 * k};
            if (b.tex.id) {  // the player's faces left, as in the game
                const float fw = float(b.tex.width) / float(std::max(1, b.frames)), size = 62 * bob;
                DrawTexturePro(b.tex, {0, 0, side ? -fw : fw, float(b.tex.height)}, {c.x - size / 2, c.y - size / 2, size, size}, {0, 0}, 0,
                               WHITE);
            } else {
                DrawCircleV(c, 22 * bob, side ? Color{110, 210, 255, 200} : Color{255, 120, 170, 200});
            }
            gfx::text(FontId::Ui, b.name, cx, box.y + box.height - 18, 13, kDim, Align::Center);
        }
    }

    // F1: every key and what the mouse does.
    void drawHelp() {
        static const char* advLines[][2] = {
            {"SPACE", "play / pause"},                  {"P", "play the selected, looped"},
            {"L", "loop on / off"},                     {"Click a clip", "select it (SHIFT: more)"},
            {"Drag a clip", "when (ALT: off the snap)"}, {"Drag a clip's end", "how long it lasts"},
            {"Drag on empty space", "select a box"},    {"Double click a track", "a new event there"},
            {"Right click a clip", "remove it"},        {"Drag a script (top)", "when it runs"},
            {"Drag a script's ends", "when it starts / stops"}, {"Wheel", "move in time"},
            {"Ctrl + wheel, - / =", "zoom (to 1 us a pixel)"}, {"SHIFT + wheel", "the tracks"},
            {"HOME / F", "the whole song / the selected"}, {"LEFT / RIGHT", "a pixel on (SHIFT: a snap)"},
            {", / .", "previous / next event"},          {"Ctrl+C / X / V", "copy / cut / paste at the line"},
            {"Ctrl+D", "duplicate at the line"},        {"Ctrl+A", "select every event"},
            {"DEL, BACKSPACE", "remove the selected"},  {"Ctrl+Z / Y", "undo / redo"},
            {"Drag the cross", "Camera Follow Pos: where"}, {"Ctrl + click the preview", "a Camera Follow Pos there"},
            {"Ctrl+S", "save"},                         {"F6, ESC", "back to the chart"},
            {"F1", "close this"}};
        if (advanced_) {
            drawKeyList("Advanced event editor: keys and mouse", advLines, int(std::size(advLines)));
            return;
        }
        static const char* lines[][2] = {
            {"SPACE", "play / pause"},               {"ENTER", "save and play"},
            {"Wheel, W/S, UP/DOWN", "move (SHIFT: 4 snaps)"}, {"A/D, PAGE UP/DOWN", "sections (SHIFT: 4)"},
            {"HOME / END", "start / end"},           {"LEFT / RIGHT", "snap"},
            {"Z / X", "zoom"},                       {"Click", "a note in the cell / remove one"},
            {"Ctrl (or SHIFT) + click", "select a note (or not)"}, {"ALT + click", "select it, give it the type"},
            {"Right click", "remove"},               {"SHIFT + drag", "select a box (Ctrl: add to it)"},
            {"Drag down a new note", "a hold"},      {"Q / E", "hold shorter / longer"},
            {"T", "next note type"},                 {"TAB", "camera side of the section"},
            {"Ctrl+C / X / V", "copy / cut / paste"}, {"Ctrl+A", "select the section"},
            {"Section tab", "copy / cut / paste the section"},
            {"Ctrl+Z / Y, F3", "undo / redo"},       {"DEL", "delete (the section with none)"},
            {"M", "mirror lanes"},                   {"[ / ]", "section BPM"},
            {"- / =", "scroll speed"},               {"1 to 0", "Vortex: a note at the line"},
            {"Ctrl+S, F2", "save"},                  {"F6", "advanced event editor"},
            {"F1, ESC", "close this"}};
        drawKeyList("Chart editor: keys and mouse", lines, int(std::size(lines)));
    }
    void drawKeyList(const char* title, const char* const (*lines)[2], int n) {
        const int rows = (n + 1) / 2;
        const Rectangle r{gfx::W / 2 - 520, gfx::H / 2 - 30 - rows * 13.0f, 1040, rows * 26.0f + 60};
        DrawRectangleRec({0, 0, gfx::W, gfx::H}, Color{0, 0, 0, 150});
        DrawRectangleRounded(r, 0.04f, 6, Color{12, 8, 20, 245});
        DrawRectangleRoundedLinesEx(r, 0.04f, 6, 1.5f, kAccent);
        gfx::text(FontId::Ui, title, r.x + r.width / 2, r.y + 12, 22, kAccent, Align::Center);
        for (int i = 0; i < n; ++i) {
            const float x = r.x + 24 + float(i / rows) * 510, y = r.y + 48 + float(i % rows) * 26;
            gfx::text(FontId::Ui, lines[i][0], x, y, 17, kInk);
            gfx::text(FontId::Ui, lines[i][1], x + 210, y, 17, kDim);
        }
        if (ui_.click) {
            help_ = false;
            ui_.used = true;
        }
    }

    // ------------------------------------------ advanced editor (#87) --
    // The events on a timeline, the way a video editor (CapCut) holds its
    // clips: a track for each event name, each event a clip from its time to
    // where it ends (its seconds, or the step it lasts to), zoomed from the
    // whole song down to a microsecond a pixel. Clips are moved and stretched
    // with the mouse, their values set in the inspector, and the song plays
    // above as the game shows it, at the playhead, changing with them.
    static constexpr float kTlLabelW = 136, kTlRulerH = 22, kTlSongH = 34, kTlRowH = 24;
    static constexpr double kTlMaxPpm = 1000.0;  // pixels a millisecond: a microsecond a pixel
    static float vdist(Vector2 a, Vector2 b) { return std::hypot(a.x - b.x, a.y - b.y); }
    // The selection without events that are gone (the chart changed under it).
    void tlValidate() {
        advSel_.erase(std::remove_if(advSel_.begin(), advSel_.end(), [&](long i) { return i < 0 || i >= long(events_.size()); }),
                      advSel_.end());
        if (selEvent_ >= long(events_.size())) selEvent_ = -1;
        if (scriptSel_ >= long(scriptClips_.size())) scriptSel_ = -1;
    }

    void setAdvanced(bool on) {
        if (on == advanced_) return;
        advanced_ = on;
        ui_.focus.clear();
        ui_.dropId.clear();
        tlDrag_ = 0;
        if (on) {
            advSel_.clear();
            if (selEvent_ >= 0 && selEvent_ < long(events_.size())) advSel_.push_back(selEvent_);
            if (!tlShown_) {  // the first time: ten seconds around the line
                tlShown_ = true;
                tlPpm_ = tlW() / 10000.0;
                tlStart_ = cur_ - 2000.0;
                tlClamp();
            }
        } else {
            selEvent_ = advSel_.empty() ? -1 : advSel_.front();
            advLoop_ = false;
        }
    }

    // Where things are: the preview top left, the inspector top right, the
    // timeline under both (its top moves with the bar between them).
    float tlTop() const { return advSplit_; }
    float tlX0() const { return 8 + kTlLabelW + 4; }
    float tlX1() const { return gfx::W - 20; }
    float tlW() const { return tlX1() - tlX0(); }
    float tlSongY() const { return tlTop() + kTlRulerH; }
    float tlRowsY() const { return tlSongY() + kTlSongH + 2; }
    float tlRowsH() const { return gfx::H - 8 - tlRowsY(); }
    float tlX(double ms) const { return float(clampv(double(tlX0()) + (ms - tlStart_) * tlPpm_, -1e6, 1e6)); }
    double tlMs(float x) const { return tlStart_ + double(x - tlX0()) / tlPpm_; }
    Rectangle advPreviewArea() const { return {8, 44, kPanelX - 24, tlTop() - 50}; }
    Rectangle advPreview() const {  // the game's picture, as large as it fits
        const Rectangle a = advPreviewArea();
        const float s = std::min(a.width / gfx::W, a.height / gfx::H), w = gfx::W * s, h = gfx::H * s;
        return {a.x + (a.width - w) * 0.5f, a.y + (a.height - h) * 0.5f, w, h};
    }

    // Zoom: from the whole song on the timeline to a microsecond a pixel.
    double tlMinPpm() { return tlW() / std::max(4000.0, songLength() + 4000.0); }
    void tlClamp() {
        tlPpm_ = clampv(tlPpm_, tlMinPpm(), kTlMaxPpm);
        const double span = tlW() / tlPpm_;
        tlStart_ = clampv(tlStart_, -span * 0.5, std::max(-span * 0.5, songLength() + 2000.0 - span * 0.5));
    }
    void tlZoomAt(double factor, float x) {
        const double at = tlMs(x);
        tlPpm_ = clampv(tlPpm_ * factor, tlMinPpm(), kTlMaxPpm);
        tlStart_ = at - double(x - tlX0()) / tlPpm_;
        tlClamp();
    }
    void tlFit() {
        tlPpm_ = tlMinPpm();
        tlStart_ = -2000.0;
        tlClamp();
    }
    void tlFrame(double a, double b) {
        const double len = std::max(b - a, 0.05);
        tlPpm_ = clampv(tlW() * 0.8 / len, tlMinPpm(), kTlMaxPpm);
        tlStart_ = a - (tlW() / tlPpm_ - len) * 0.5;
        tlClamp();
    }
    // The selected events (or the line) on the screen, filling most of it.
    void frameSelection() {
        if (scriptSel_ >= 0 && advSel_.empty()) {
            const ScriptClip& c = scriptClips_[size_t(scriptSel_)];
            tlFrame(c.startMs, scriptEnd(c));
            return;
        }
        if (advSel_.empty()) {
            tlStart_ = cur_ - tlW() * 0.5 / tlPpm_;
            tlClamp();
            return;
        }
        double a = 1e300, b = -1e300;
        for (long i : advSel_) {
            a = std::min(a, events_[size_t(i)].timeMs);
            b = std::max(b, std::max(events_[size_t(i)].timeMs, eventEndMs(events_[size_t(i)])));
        }
        if (b - a < 1.0) {  // one moment: in the middle, at this zoom
            tlStart_ = a - tlW() * 0.5 / tlPpm_;
            tlClamp();
            return;
        }
        tlFrame(a, b);
    }
    // A time moved with the mouse: onto the line when close to it, else onto
    // the snap (ALT, or the snap off: where it is, to the pixel).
    double tlSnap(double ms, bool alt) {
        if (alt) return ms;
        if (std::fabs((ms - cur_) * tlPpm_) < 6) return cur_;
        if (!advSnap_) return ms;
        return msAtBeat(snapBeat(beatAt(ms)));
    }
    // m:ss and as many decimals as wanted (up to the microsecond).
    static std::string fmtClock(double ms, int dec) {
        dec = std::clamp(dec, 0, 6);
        long long unit = 1;
        for (int i = 0; i < dec; ++i) unit *= 10;
        const long long total = std::llround(std::fabs(ms) / 1000.0 * double(unit));
        const long long secs = total / unit, frac = total % unit;
        std::string s = TextFormat("%s%lld:%02lld", ms < 0 && total ? "-" : "", secs / 60, secs % 60);
        if (dec > 0) s += TextFormat(".%0*lld", dec, frac);
        return s;
    }
    // The decimals that tell times apart at the timeline's zoom.
    int tlDecimals() const {
        const double msPerPx = 1.0 / tlPpm_;
        return msPerPx >= 1 ? 3 : std::min(6, 3 + int(std::ceil(-std::log10(msPerPx) - 1e-9)));
    }

    // What the timeline knows of the events, made again when they change:
    // the tracks (names, in the order they first came, kept as they were),
    // each event's track and end, the longest clip.
    void tlCache() {
        if (tlGen_ == editGen_ && tlCount_ == events_.size()) return;
        tlGen_ = editGen_;
        tlCount_ = events_.size();
        std::unordered_map<std::string, uint16_t> rowOf;
        std::unordered_map<std::string, bool> used;
        for (const psych::ChartEvent& e : events_) used[e.name] = true;
        std::vector<std::string> names;
        for (const std::string& n : tlNames_)
            if (used.count(n) && !rowOf.count(n) && names.size() < 65535) {
                rowOf.emplace(n, uint16_t(names.size()));
                names.push_back(n);
            }
        for (const psych::ChartEvent& e : events_)
            if (!rowOf.count(e.name) && names.size() < 65535) {
                rowOf.emplace(e.name, uint16_t(names.size()));
                names.push_back(e.name);
            }
        tlNames_.swap(names);
        tlColours_.clear();
        tlHasLen_.clear();
        for (const std::string& n : tlNames_) {
            tlColours_.push_back(tlColour(n));
            tlHasLen_.push_back(durField(n) != nullptr);
        }
        tlCounts_.assign(tlNames_.size(), 0);
        tlRow_.resize(events_.size());
        tlEnd_.resize(events_.size());
        tlLongest_ = 0;
        for (size_t i = 0; i < events_.size(); ++i) {
            const auto it = rowOf.find(events_[i].name);
            tlRow_[i] = it == rowOf.end() ? 0 : it->second;
            if (tlRow_[i] < tlCounts_.size()) ++tlCounts_[tlRow_[i]];
            tlEnd_[i] = std::max(events_[i].timeMs, eventEndMs(events_[i]));
            tlLongest_ = std::max(tlLongest_, tlEnd_[i] - events_[i].timeMs);
        }
    }
    static Color tlColour(const std::string& name) {
        static const Color pal[] = {{255, 140, 170, 255}, {120, 200, 255, 255}, {140, 230, 160, 255}, {255, 200, 110, 255},
                                    {190, 150, 255, 255}, {255, 160, 90, 255},  {110, 230, 220, 255}, {240, 120, 230, 255},
                                    {200, 220, 120, 255}, {150, 170, 255, 255}};
        size_t h = 1469598103934665603ull;  // FNV-1a: the same colour for a name every time
        for (unsigned char c : name) h = (h ^ c) * 1099511628211ull;
        return pal[h % std::size(pal)];
    }

    // ------------------------------------------------ the selection --
    bool tlSelected(long i) const { return std::binary_search(advSel_.begin(), advSel_.end(), i); }
    // Only this one; with add, this one in (or out, when it was in).
    void tlSelect(long i, bool add) {
        scriptSel_ = -1;
        if (!add) advSel_.clear();
        const auto it = std::lower_bound(advSel_.begin(), advSel_.end(), i);
        if (it != advSel_.end() && *it == i) {
            if (add) advSel_.erase(it);
        } else {
            advSel_.insert(it, i);
        }
        selEvent_ = advSel_.empty() ? -1 : advSel_.front();
    }
    void tlUnselect() {
        advSel_.clear();
        selEvent_ = -1;
        scriptSel_ = -1;
    }
    // The events in time order again, the selection following them.
    void resortEvents() {
        std::vector<char> mark(events_.size(), 0);
        for (long i : advSel_)
            if (i >= 0 && size_t(i) < mark.size()) mark[size_t(i)] = 1;
        std::vector<size_t> order(events_.size());
        std::iota(order.begin(), order.end(), size_t(0));
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return events_[a].timeMs < events_[b].timeMs; });
        std::vector<psych::ChartEvent> sorted;
        sorted.reserve(events_.size());
        advSel_.clear();
        for (size_t k = 0; k < order.size(); ++k) {
            sorted.push_back(std::move(events_[order[k]]));
            if (mark[order[k]]) advSel_.push_back(long(k));
        }
        events_.swap(sorted);
        selEvent_ = advSel_.empty() ? -1 : advSel_.front();
        dirty_ = statsDirty_ = true;
        edited();
    }
    // The selected events moved by ms (none before the song's start). Moves
    // close together (the arrow keys held) are one undo step.
    void moveSelected(double ms, bool merge = false) {
        if (advSel_.empty() || ms == 0) return;
        double first = 1e300;
        for (long i : advSel_) first = std::min(first, events_[size_t(i)].timeMs);
        ms = std::max(ms, -first);
        if (ms == 0) return;
        const double now = app().now;
        if (!(merge && now - nudgeAt_ < 0.6)) snapshot();
        nudgeAt_ = merge ? now : -10;
        for (long i : advSel_) {
            psych::ChartEvent& e = events_[size_t(i)];
            // An event that lasts to a step of the song (Rainbow Eyesore's
            // Last step) keeps its length: that step moves with it, as the
            // clip did while it was dragged.
            const edtools::EventField* f = durField(e.name);
            const double end = f && f->kind == edtools::FieldKind::EndStep ? eventEndMs(e) : e.timeMs;
            const bool toStep = end > e.timeMs;  // one that lasts (Last step past its own)
            e.timeMs += ms;
            if (toStep) writeLength(e, *f, fieldNum(std::round(beatAt(end + ms) * 4.0 * 1e4) / 1e4));
        }
        resortEvents();
    }
    // A clip's end dragged: its seconds, or the step it lasts to.
    void setEventEnd(long i, double endMs) {
        psych::ChartEvent& e = events_[size_t(i)];
        const edtools::EventField* f = durField(e.name);
        if (!f) return;
        endMs = std::max(endMs, e.timeMs);
        const std::string v = f->kind == edtools::FieldKind::EndStep ? fieldNum(std::round(beatAt(endMs) * 4.0 * 1e4) / 1e4)
                              : f->kind == edtools::FieldKind::Steps
                                  ? fieldNum(std::round((beatAt(endMs) - beatAt(e.timeMs)) * 4.0 * 1e4) / 1e4)
                                  : fieldNum(std::round((endMs - e.timeMs) * 1e3) / 1e6);
        writeLength(e, *f, v);
        dirty_ = statsDirty_ = true;
        edited();
    }
    // ------------------------------------- the song's scripts (issue #102) --
    // The song's own scripts (data/<song>/) on the timeline, each a clip of
    // when it runs: from its start (loaded then) to its end (stopped), saved
    // in the chart as ghScriptTimes.
    struct ScriptClip {
        std::string file;
        double startMs = 0, endMs = -1;  // endMs below 0: with the song
    };
    void syncScriptClips() {
        std::vector<std::string> files;
        if (entry_ && !entry_->dataDir.empty()) {
            std::error_code ec;
            for (fs::directory_iterator it(toPath(entry_->dataDir), ec), end; !ec && it != end; it.increment(ec)) {
                std::error_code e2;
                const std::string n = pathStr(it->path().filename());
                if (it->is_regular_file(e2) &&
                    (endsWithI(n, ".lua") || endsWithI(n, ".hx") || endsWithI(n, ".hscript") || endsWithI(n, ".hxs")))
                    files.push_back(n);
            }
        }
        std::sort(files.begin(), files.end());
        const std::vector<edtools::ScriptWindow> w = edtools::scriptWindows(songExtras_);
        scriptClips_.clear();
        for (const std::string& f : files) {
            ScriptClip c;
            c.file = f;
            for (const edtools::ScriptWindow& x : w)
                if (x.file == f) {
                    c.startMs = x.startMs;
                    c.endMs = x.endMs;
                }
            scriptClips_.push_back(std::move(c));
        }
        if (scriptSel_ >= long(scriptClips_.size())) scriptSel_ = -1;
    }
    double scriptEnd(const ScriptClip& c) { return c.endMs < 0 ? std::max(songLength(), c.startMs) : c.endMs; }
    // A script's time: from a (none before the song) to b (below 0: the
    // song's end). Changes close together (a button held) are one undo step.
    void setScriptSpan(long k, double a, double b, bool merge = false) {
        if (k < 0 || k >= long(scriptClips_.size())) return;
        ScriptClip& c = scriptClips_[size_t(k)];
        a = std::max(0.0, a);
        b = b < 0 ? -1.0 : std::max(a, b);
        if (a == c.startMs && b == c.endMs) return;
        const double now = app().now;
        if (!(merge && now - nudgeAt_ < 0.6)) snapshot();
        nudgeAt_ = merge ? now : -10;
        c.startMs = a;
        c.endMs = b;
        std::vector<edtools::ScriptWindow> w = edtools::scriptWindows(songExtras_);  // others' (no such file here) kept
        w.erase(std::remove_if(w.begin(), w.end(),
                               [&](const edtools::ScriptWindow& x) {
                                   return std::any_of(scriptClips_.begin(), scriptClips_.end(),
                                                      [&](const ScriptClip& s2) { return s2.file == x.file; });
                               }),
                w.end());
        for (const ScriptClip& s2 : scriptClips_) w.push_back({s2.file, s2.startMs, s2.endMs});
        edtools::setScriptWindows(songExtras_, w);
        dirty_ = true;
        edited();
    }
    void scriptSelect(long k) {
        advSel_.clear();
        selEvent_ = -1;
        scriptSel_ = k;
    }
    void advDelete() {
        if (advSel_.empty()) return;
        snapshot();
        std::vector<char> mark(events_.size(), 0);
        for (long i : advSel_) mark[size_t(i)] = 1;
        size_t w = 0;
        for (size_t r = 0; r < events_.size(); ++r)
            if (!mark[r]) {
                if (w != r) events_[w] = std::move(events_[r]);  // never onto itself: a string moved onto itself is left empty
                ++w;
            }
        const size_t gone = events_.size() - w;
        events_.resize(w);
        tlUnselect();
        dirty_ = statsDirty_ = true;
        flash(TextFormat("%zu event%s removed", gone, gone == 1 ? "" : "s"));
    }
    // New events, selected (the others no longer).
    void advInsert(std::vector<psych::ChartEvent> add) {
        if (add.empty()) return;
        snapshot();
        const size_t base = events_.size();
        for (psych::ChartEvent& e : add) {
            e.timeMs = std::max(0.0, e.timeMs);
            events_.push_back(std::move(e));
        }
        advSel_.clear();
        for (size_t i = base; i < events_.size(); ++i) advSel_.push_back(long(i));
        resortEvents();
    }
    // The selected events, from the first one's time.
    std::vector<psych::ChartEvent> selectedEvents() const {
        std::vector<psych::ChartEvent> out;
        if (advSel_.empty()) return out;
        const double base = events_[size_t(advSel_.front())].timeMs;
        for (long i : advSel_) {
            psych::ChartEvent e = events_[size_t(i)];
            e.timeMs -= base;
            out.push_back(std::move(e));
        }
        return out;
    }
    // Events at the line (on the snap), as they were apart.
    void putAtLine(std::vector<psych::ChartEvent> evs) {
        const double at = advSnap_ ? msAtBeat(snapBeat(beatAt(cur_))) : cur_;
        for (psych::ChartEvent& e : evs) e.timeMs += at;
        advInsert(std::move(evs));
    }
    // An event of this name at a time, with the values of the one of that
    // name closest before it (else after it): repeating one is a click.
    psych::ChartEvent likeNeighbour(const std::string& name, double t) const {
        psych::ChartEvent best;
        best.name = name;
        double bestD = 1e300;
        for (const psych::ChartEvent& e : events_)
            if (e.name == name) {
                const double d = e.timeMs <= t ? t - e.timeMs : e.timeMs - t + 1e12;
                if (d < bestD) {
                    bestD = d;
                    best = e;
                }
            }
        best.timeMs = t;
        return best;
    }
    // The event before / after the line (selected, the line put there).
    void gotoEvent(int dir) {
        if (events_.empty()) return;
        long i = -1;
        if (dir > 0) {
            const auto it = std::upper_bound(events_.begin(), events_.end(), cur_ + 1e-6,
                                             [](double v, const psych::ChartEvent& e) { return v < e.timeMs; });
            if (it != events_.end()) i = long(it - events_.begin());
        } else {
            const auto it = std::lower_bound(events_.begin(), events_.end(), cur_ - 1e-6,
                                             [](const psych::ChartEvent& e, double v) { return e.timeMs < v; });
            if (it != events_.begin()) i = long(it - events_.begin()) - 1;
        }
        if (i < 0) return;
        if (playing_) stopPlay();
        cur_ = events_[size_t(i)].timeMs;
        tlSelect(i, false);
        if (tlX(cur_) < tlX0() + 20 || tlX(cur_) > tlX1() - 20) {
            tlStart_ = cur_ - tlW() * 0.3 / tlPpm_;
            tlClamp();
        }
    }
    // The loop: the selected events (a moment before and after), else what the timeline shows.
    void setLoop() {
        if (scriptSel_ >= 0 && advSel_.empty()) {
            const ScriptClip& c = scriptClips_[size_t(scriptSel_)];
            loopA_ = c.startMs;
            loopB_ = std::max(c.startMs + 100.0, scriptEnd(c));
        } else if (!advSel_.empty()) {
            double a = 1e300, b = -1e300;
            for (long i : advSel_) {
                a = std::min(a, events_[size_t(i)].timeMs);
                b = std::max(b, std::max(events_[size_t(i)].timeMs, eventEndMs(events_[size_t(i)])));
            }
            loopA_ = std::max(0.0, a - 1000.0);
            loopB_ = b + 1000.0;
        } else {
            loopA_ = std::max(0.0, tlStart_);
            loopB_ = std::max(loopA_ + 100.0, tlMs(tlX1()));
        }
    }
    void toggleLoop() {
        advLoop_ = !advLoop_;
        if (advLoop_) setLoop();
    }
    // P: the selected events played from a second before them, looped.
    void playSelection() {
        if (playing_) stopPlay();
        advLoop_ = true;
        setLoop();
        cur_ = loopA_;
        togglePlay();
    }
    // Spread evenly: the selected events from the first one's time to the last one's.
    void spreadSelection() {
        if (advSel_.size() < 3) return;
        snapshot();
        const double a = events_[size_t(advSel_.front())].timeMs, b = events_[size_t(advSel_.back())].timeMs;
        const size_t n = advSel_.size();
        for (size_t k = 0; k < n; ++k) events_[size_t(advSel_[k])].timeMs = a + (b - a) * double(k) / double(n - 1);
        resortEvents();
    }

    // ----------------------------------------------------- the keys --
    void updateAdvanced(const Input& in, bool ctrl, bool shift) {
        tlValidate();
        const bool alt = in.isDown(KEY_LEFT_ALT) || in.isDown(KEY_RIGHT_ALT);
        if (in.pressed(KEY_P)) playSelection();
        if (in.pressed(KEY_L)) toggleLoop();
        if (in.pressed(KEY_HOME)) tlFit();
        if (in.pressed(KEY_END)) {
            cur_ = songLength();
            frameSelection();
        }
        if (in.pressed(KEY_F)) frameSelection();
        const float px = clampv(tlX(cur_), tlX0(), tlX1());
        if (in.pressed(KEY_EQUAL) || in.pressed(KEY_KP_ADD)) tlZoomAt(1.5, px);
        if (in.pressed(KEY_MINUS) || in.pressed(KEY_KP_SUBTRACT)) tlZoomAt(1.0 / 1.5, px);
        if ((ctrl && in.pressed(KEY_Z)) || in.pressed(KEY_F3)) {
            undo();
            tlUnselect();
        }
        if (ctrl && in.pressed(KEY_Y)) {
            redo();
            tlUnselect();
        }
        if ((ctrl && in.pressed(KEY_S)) || in.pressed(KEY_F2)) save(false);
        if (ctrl && in.pressed(KEY_A)) {
            scriptSel_ = -1;
            advSel_.resize(events_.size());
            std::iota(advSel_.begin(), advSel_.end(), 0L);
            selEvent_ = advSel_.empty() ? -1 : 0;
        }
        if (ctrl && (in.pressed(KEY_C) || in.pressed(KEY_X)) && !advSel_.empty()) {
            evClip_ = selectedEvents();
            flash(TextFormat("%zu event%s copied", evClip_.size(), evClip_.size() == 1 ? "" : "s"));
            if (in.pressed(KEY_X)) advDelete();
        }
        if (ctrl && in.pressed(KEY_V) && !evClip_.empty()) putAtLine(evClip_);
        if (ctrl && in.pressed(KEY_D) && !advSel_.empty()) putAtLine(selectedEvents());
        if (in.pressed(KEY_DELETE) || in.pressed(KEY_BACKSPACE)) advDelete();
        if (in.pressed(KEY_COMMA)) gotoEvent(-1);
        if (in.pressed(KEY_PERIOD)) gotoEvent(1);
        // LEFT / RIGHT: the selected events (else the line) a pixel on, SHIFT a snap.
        if (const int dir = in.arrowRight() ? 1 : in.arrowLeft() ? -1 : 0; dir != 0 && !ctrl) {
            const double by = shift ? 60000.0 / bpmAt(cur_) * snapBeats() : 1.0 / tlPpm_;
            if (!advSel_.empty() && !alt) {
                moveSelected(dir * by, true);
            } else if (scriptSel_ >= 0 && !alt) {
                const ScriptClip& c = scriptClips_[size_t(scriptSel_)];
                const double d = std::max(dir * by, -c.startMs);
                setScriptSpan(scriptSel_, c.startMs + d, c.endMs < 0 ? -1.0 : c.endMs + d, true);
            } else {
                if (playing_) stopPlay();
                cur_ = std::max(0.0, cur_ + dir * by);
            }
        }
        if (in.pressed(KEY_ENTER) || in.pressed(KEY_KP_ENTER)) {
            if (save(true)) return;
        }
        if (in.back() && !in.pressed(KEY_BACKSPACE) && ui_.dropId.empty()) {  // ESC: the help, the selection, then back
            if (help_) help_ = false;
            else if (!advSel_.empty() || scriptSel_ >= 0) tlUnselect();
            else setAdvanced(false);
        }
        // While it plays: the loop, and the timeline turning its page.
        if (playing_) {
            if (advLoop_ && loopB_ > loopA_ && cur_ >= loopB_) {
                stopPlay();
                cur_ = loopA_;
                togglePlay();
            }
            if (tlDrag_ == 0 && (tlX(cur_) > tlX1() - 30 || tlX(cur_) < tlX0())) {
                tlStart_ = cur_ - tlW() * 0.1 / tlPpm_;
                tlClamp();
            }
        }
    }

    // --------------------------------------------------- the screen --
    void drawAdvanced() {
        tlValidate();
        if (ui_.click) ui_.focus.clear();  // a click anywhere ends typing; a text field takes it back
        const bool click = ui_.click, rclick = ui_.rclick;
        const float wheel = ui_.wheel;
        const bool live = ui_.dropId.empty() && !help_;  // an open list or the help takes the clicks
        if (help_) {
            ui_.dropId.clear();
            ui_.click = ui_.rclick = false;
            ui_.wheel = 0;
        }
        DrawRectangleRec({0, 0, gfx::W, 40}, Color{8, 5, 14, 235});
        drawAdvBar();
        drawAdvPreview(live);
        drawInspector();
        drawTimeline(live);
        // The bar between the top and the timeline: dragged, the timeline grows or shrinks.
        {
            const Rectangle grip{8, tlTop() - 7, gfx::W - 16, 6};
            const bool hot = tlDrag_ == 5 || (live && ui_.hover(grip));
            if (live && ui_.click && !ui_.used && ui_.hover(grip)) {
                tlDrag_ = 5;
                ui_.used = true;
            }
            if (tlDrag_ == 5) {
                advSplit_ = clampv(ui_.mouse.y + 4, 300.0f, 620.0f);
                if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT)) tlDrag_ = 0;
            }
            DrawRectangleRounded({gfx::W * 0.5f - 30, tlTop() - 6, 60, 4}, 1.0f, 4, hot ? kAccent : Color{110, 92, 150, 200});
        }
        drawMenus();
        if (help_) {
            ui_.click = click;
            drawHelp();
        }
        ui_.overlays();
        ui_.click = click;
        ui_.rclick = rclick;
        ui_.wheel = wheel;
        const Rectangle pv = advPreview();
        if (app().now - flashAt_ < 3.0)
            gfx::text(FontId::Ui, flash_, pv.x + pv.width * 0.5f, pv.y + pv.height - 40, 22,
                      gfx::fade(gfx::rgb(0xFFE08A), float(std::min(1.0, 3.0 - (app().now - flashAt_)))), Align::Center, 1.5f);
    }

    // The top bar: back to the chart, the transport, the time, the snap.
    void drawAdvBar() {
        const Rectangle mb = menuBar();
        float x = std::max(mb.x + mb.width + 10, 250.0f);
        const float y = 5, h = 30;
        if (ui_.button({x, y, 108, h}, "Chart (F6)")) setAdvanced(false);
        x += 114;
        if (ui_.button({x, y, 34, h}, "|<")) {
            if (playing_) stopPlay();
            cur_ = 0;
            tlStart_ = -tlW() * 0.05 / tlPpm_;
            tlClamp();
        }
        x += 38;
        if (ui_.button({x, y, 34, h}, "<<")) gotoEvent(-1);
        x += 38;
        if (ui_.button({x, y, 66, h}, playing_ ? "Pause" : "Play", playing_)) togglePlay();
        x += 70;
        if (ui_.button({x, y, 34, h}, ">>")) gotoEvent(1);
        x += 38;
        if (ui_.button({x, y, 58, h}, "Loop", advLoop_)) toggleLoop();
        x += 66;
        gfx::text(FontId::Ui, fmtClock(cur_, tlDecimals()), x, 4, 19, kInk);
        gfx::text(FontId::Ui, TextFormat("step %.3f   section %d", beatAt(cur_) * 4.0, sectionAt(cur_)), x, 23, 13, kDim);
        // The snap: off, or a part of a bar.
        std::vector<std::string> snaps{"Off"};
        for (int s : kSnaps) snaps.push_back(TextFormat("1/%d", s));
        int idx = advSnap_ ? snapIdx_ + 1 : 0;
        if (ui_.choice({gfx::W - 250, y, 242, h}, "Snap", snaps, idx, 56)) {
            advSnap_ = idx > 0;
            if (idx > 0) snapIdx_ = idx - 1;
        }
    }

    // The song as the game plays it, at the playhead; Camera Follow Pos
    // events show where they put the camera (a cross to drag), and a CTRL
    // click puts one there.
    void drawAdvPreview(bool live) {
        const Rectangle area = advPreviewArea(), v = advPreview();
        DrawRectangleRounded(area, 0.02f, 6, Color{8, 5, 14, 255});
        drawFullPreview(v);
        DrawRectangleLinesEx(v, 1.0f, Color{110, 92, 150, 160});
        const std::string tc = fmtClock(cur_, tlDecimals()) + TextFormat("   step %.2f", beatAt(cur_) * 4.0);
        DrawRectangleRounded({v.x + 6, v.y + 6, gfx::measure(FontId::Ui, tc, 16).x + 16, 24}, 0.3f, 4, Color{0, 0, 0, 150});
        gfx::text(FontId::Ui, tc, v.x + 14, v.y + 9, 16, kInk);
        float sx = 0, sy = 0, z = 1;
        if (!full_ || !full_->previewCamera(sx, sy, z)) {
            if (tlDrag_ == 6) tlDrag_ = 0;
            return;
        }
        // The game's picture in the view, and its camera: where a point of the stage is.
        const float fit = std::min(v.width / gfx::W, v.height / gfx::H);
        const float ox = v.x + (v.width - gfx::W * fit) * 0.5f, oy = v.y + (v.height - gfx::H * fit) * 0.5f;
        const float cw = gfx::W * 0.5f, ch = gfx::H * 0.5f;
        // A cross being dragged keeps the camera it was grabbed with: the live one
        // goes after the new spot, and the mouse must not chase it.
        auto toView = [&](double wx, double wy, bool held = false) {
            const float x = held ? crossCam_[0] : sx, y = held ? crossCam_[1] : sy, k = held ? crossCam_[2] : z;
            return Vector2{ox + float((wx - x - cw) * k + cw) * fit, oy + float((wy - y - ch) * k + ch) * fit};
        };
        auto toWorld = [&](Vector2 p, bool held = false) {
            const float x = held ? crossCam_[0] : sx, y = held ? crossCam_[1] : sy, k = held ? crossCam_[2] : z;
            return Vector2{float((p.x - ox) / fit - cw) / k + cw + x, float((p.y - oy) / fit - ch) / k + ch + y};
        };
        const std::string cam = TextFormat("camera %.0f, %.0f   zoom %.3f", sx + cw, sy + ch, z);
        DrawRectangleRounded({v.x + 6, v.y + v.height - 30, gfx::measure(FontId::Ui, cam, 15).x + 16, 24}, 0.3f, 4, Color{0, 0, 0, 150});
        gfx::text(FontId::Ui, cam, v.x + 14, v.y + v.height - 26, 15, kDim);
        const bool inView = CheckCollisionPointRec(ui_.mouse, v);
        const bool ctrl = ui_.in && (ui_.in->isDown(KEY_LEFT_CONTROL) || ui_.in->isDown(KEY_RIGHT_CONTROL));
        BeginScissorMode(int(gfx::canvasOrigin().x + v.x * gfx::canvasScale()), int(gfx::canvasOrigin().y + v.y * gfx::canvasScale()),
                         int(v.width * gfx::canvasScale()), int(v.height * gfx::canvasScale()));
        for (long i : advSel_) {
            if (i < 0 || size_t(i) >= events_.size()) continue;
            psych::ChartEvent& e = events_[size_t(i)];
            if (!edtools::hasPosition(e.name)) continue;
            char* end1 = nullptr;
            char* end2 = nullptr;
            (void)std::strtod(e.v1.c_str(), &end1);
            (void)std::strtod(e.v2.c_str(), &end2);
            const bool set = end1 != e.v1.c_str() && end2 != e.v2.c_str();  // both numbers
            const bool held = tlDrag_ == 6 && crossEv_ == i;
            if (held) {  // dragged: the values follow the mouse, to a tenth of a pixel
                const Vector2 w = toWorld(ui_.mouse, true);
                e.v1 = fieldNum(std::round(double(w.x) * 10) / 10);
                e.v2 = fieldNum(std::round(double(w.y) * 10) / 10);
                dirty_ = statsDirty_ = true;
                edited();
                if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT)) tlDrag_ = 0;
            } else if (!set) {
                continue;  // empty: the camera goes back to the section's
            }
            const Vector2 p = toView(std::strtod(e.v1.c_str(), nullptr), std::strtod(e.v2.c_str(), nullptr), held);
            const bool hot = held || (live && vdist(ui_.mouse, p) < 14);
            const Color c = hot ? kAccent : Color{255, 255, 255, 230};
            DrawCircleLinesV(p, 11, c);
            DrawCircleLinesV(p, 12, gfx::fade(BLACK, 0.6f));
            DrawLineEx({p.x - 22, p.y}, {p.x - 6, p.y}, 2, c);
            DrawLineEx({p.x + 6, p.y}, {p.x + 22, p.y}, 2, c);
            DrawLineEx({p.x, p.y - 22}, {p.x, p.y - 6}, 2, c);
            DrawLineEx({p.x, p.y + 6}, {p.x, p.y + 22}, 2, c);
            gfx::text(FontId::Ui, e.v1 + ", " + e.v2, p.x + 16, p.y + 12, 14, c);
            if (live && hot && ui_.click && !ui_.used && tlDrag_ == 0) {
                snapshot();
                tlDrag_ = 6;
                crossEv_ = i;
                crossCam_[0] = sx;
                crossCam_[1] = sy;
                crossCam_[2] = z;
                ui_.used = true;
            }
        }
        EndScissorMode();
        // CTRL + click: a Camera Follow Pos there, at the line.
        if (live && inView && ctrl && ui_.click && !ui_.used && tlDrag_ == 0) {
            const Vector2 w = toWorld(ui_.mouse);
            psych::ChartEvent e;
            e.name = "Camera Follow Pos";
            e.v1 = fieldNum(std::round(double(w.x) * 10) / 10);
            e.v2 = fieldNum(std::round(double(w.y) * 10) / 10);
            e.timeMs = 0;
            putAtLine({e});
            ui_.used = true;
        }
    }

    // The ease of an event that has one (Tween Camera Zoom...): its curve,
    // and where the playhead is on it.
    void drawEaseCurve(const psych::ChartEvent& e, double endMs, float x, float& y, float w) {
        size_t n = 0;
        const edtools::EventField* f = edtools::eventFields(e.name, n);
        const edtools::EventField* ef = nullptr;
        for (size_t i = 0; f && i < n; ++i)
            if (f[i].kind == edtools::FieldKind::Choice && f[i].choices && !*f[i].choices) ef = &f[i];
        if (!ef) return;
        std::string ease = edtools::fieldText(*ef, e.v1, e.v2);
        if (ease.empty()) ease = ef->def;
        const Rectangle r{x, y, w, 76};
        DrawRectangleRounded(r, 0.1f, 4, Color{20, 14, 34, 255});
        float vals[65];
        float lo = 0, hi = 1;
        for (int k = 0; k <= 64; ++k) {
            vals[k] = float(psych::ease(ease, k / 64.0));
            lo = std::min(lo, vals[k]);
            hi = std::max(hi, vals[k]);
        }
        auto pt = [&](float t, float v) {
            return Vector2{r.x + 8 + t * (r.width - 16), r.y + r.height - 8 - (v - lo) / std::max(1e-3f, hi - lo) * (r.height - 16)};
        };
        DrawLineEx(pt(0, 0), pt(1, 0), 1, Color{90, 76, 130, 200});
        DrawLineEx(pt(0, 1), pt(1, 1), 1, Color{90, 76, 130, 200});
        for (int k = 1; k <= 64; ++k) DrawLineEx(pt((k - 1) / 64.0f, vals[k - 1]), pt(k / 64.0f, vals[k]), 2, kAccent);
        if (endMs > e.timeMs && cur_ >= e.timeMs && cur_ <= endMs) {
            const float t = float((cur_ - e.timeMs) / (endMs - e.timeMs));
            DrawCircleV(pt(t, float(psych::ease(ease, t))), 5, WHITE);
        }
        gfx::text(FontId::Ui, ease, r.x + r.width - 8, r.y + 6, 14, kDim, Align::Right);
        y += r.height + 8;
    }

    // The inspector: the selected events' when, how long, what and where;
    // with none, a new event to add.
    void drawInspector() {
        const Rectangle box{kPanelX - 8, 44, gfx::W - kPanelX, tlTop() - 50};
        DrawRectangleRounded(box, 0.03f, 6, kPanel);
        const Rectangle view{box.x, box.y + 6, box.width, box.height - 12};
        const float x = kPanelX, w = gfx::W - kPanelX - 30, gap = 8;
        float y = view.y + 4 - inspScroll_;
        auto row = [&](float h = 30) {
            const Rectangle r{x, y, w, h};
            y += h + gap;
            return r;
        };
        auto half = [&](int i) { return Rectangle{x + i * (w * 0.5f + 4), y, w * 0.5f - 4, 30}; };
        auto quarter = [&](int i) {
            const float qw = (w - 12) / 4;
            return Rectangle{x + i * (qw + 4), y, qw, 30};
        };
        auto heading = [&](const std::string& s) {
            gfx::text(FontId::Ui, s, x, y, 18, kAccent);
            y += 26;
        };
        auto note = [&](const std::string& s) {
            gfx::text(FontId::Ui, s, x, y, 15, kDim);
            y += 20;
        };
        ui_.beginClip(view);
        const double snapMs = 60000.0 / bpmAt(cur_) * snapBeats();
        // The nudge buttons: the selection a snap or a microsecond on.
        auto nudges = [&]() {  // true when they moved (the events are in a new order)
            const std::string s = TextFormat("1/%d", kSnaps[snapIdx_]);
            double by = 0;
            bool merge = false;
            if (ui_.button(quarter(0), "-" + s)) by = -snapMs;
            if (ui_.button(quarter(1), "-1 us")) by = -0.001, merge = true;
            if (ui_.button(quarter(2), "+1 us")) by = 0.001, merge = true;
            if (ui_.button(quarter(3), "+" + s)) by = snapMs;
            y += 30 + gap;
            if (by == 0) return false;
            moveSelected(by, merge);
            return true;
        };
        // Each part stops (break) where the events change order or count: what
        // it holds of them is no longer right; the next frame shows them again.
        // Buttons that change a length or a time: a snap, or a millisecond, less or more.
        auto steps4 = [&](double& by, bool& merge) {
            const std::string s = TextFormat("1/%d", kSnaps[snapIdx_]);
            if (ui_.button(quarter(0), "-" + s)) by = -snapMs;
            if (ui_.button(quarter(1), "-1 ms")) by = -1, merge = true;
            if (ui_.button(quarter(2), "+1 ms")) by = 1, merge = true;
            if (ui_.button(quarter(3), "+" + s)) by = snapMs;
            y += 30 + gap;
        };
        do {
        if (scriptSel_ >= 0 && advSel_.empty() && size_t(scriptSel_) < scriptClips_.size()) {
            // A script of the song (issue #102): when it runs.
            const long k = scriptSel_;
            const ScriptClip c = scriptClips_[size_t(k)];
            const double end = scriptEnd(c);
            heading(c.file);
            note("The song's script: it starts (loads) at its");
            note("start and stops at its end.");
            heading("When");
            double a = c.startMs;
            if (ui_.stepper(row(), "Starts at (ms)", a, snapMs, 0, kNoTop, "%.3f")) {  // moved, its length kept
                const double by = std::max(0.0, a) - c.startMs;
                setScriptSpan(k, c.startMs + by, c.endMs < 0 ? -1.0 : c.endMs + by, true);
                break;
            }
            note(fmtClock(c.startMs, 6) + TextFormat("   step %.4f", beatAt(c.startMs) * 4.0));
            {
                double by = 0;
                bool merge = false;
                steps4(by, merge);
                by = std::max(by, -c.startMs);
                if (by != 0) {
                    setScriptSpan(k, c.startMs + by, c.endMs < 0 ? -1.0 : c.endMs + by, merge);
                    break;
                }
            }
            heading("How long");
            bool toEnd = c.endMs < 0;
            if (ui_.check(row(), "Until the song ends", toEnd)) {
                setScriptSpan(k, c.startMs, toEnd ? -1.0 : end);
                break;
            }
            double len = end - c.startMs;
            if (ui_.stepper(row(), "Length (ms)", len, snapMs, 0, kNoTop, "%.3f")) {
                setScriptSpan(k, c.startMs, c.startMs + std::max(0.0, len), true);
                break;
            }
            double st = (beatAt(end) - beatAt(c.startMs)) * 4.0;
            if (ui_.stepper(row(), "Length (steps)", st, snapBeats() * 4.0, 0, kNoTop, "%.4f")) {
                setScriptSpan(k, c.startMs, msAtBeat(beatAt(c.startMs) + std::max(0.0, st) / 4.0), true);
                break;
            }
            {
                double by = 0;
                bool merge = false;
                steps4(by, merge);
                if (by != 0) {
                    setScriptSpan(k, c.startMs, std::max(c.startMs, end + by), merge);
                    break;
                }
            }
            note(c.endMs < 0 ? "Until the song ends (" + fmtClock(end, 3) + ")" : "Until " + fmtClock(end, 3));
            if (c.endMs >= 0 && c.endMs <= c.startMs) note("No length: the game never runs it.");
            if (ui_.button(half(0), "Start at the line")) {  // moved there, its length kept
                const double by = cur_ - c.startMs;
                setScriptSpan(k, cur_, c.endMs < 0 ? -1.0 : c.endMs + by);
                break;
            }
            if (ui_.button(half(1), "End at the line")) {
                if (cur_ > c.startMs) setScriptSpan(k, c.startMs, cur_);
                else flash("The line is before its start");
                break;
            }
            y += 30 + gap;
            if (ui_.button(half(0), "The whole song")) {
                setScriptSpan(k, 0, -1);
                break;
            }
            if (ui_.button(half(1), "Line to it")) {
                if (playing_) stopPlay();
                cur_ = c.startMs;
            }
            y += 30 + gap;
            if (ui_.button(half(0), "Play it (P)")) playSelection();
            if (ui_.button(half(1), "Frame it (F)")) frameSelection();
            y += 30 + gap;
        } else if (advSel_.size() == 1) {
            const long i = advSel_.front();
            selEvent_ = i;
            psych::ChartEvent& e = events_[size_t(i)];
            heading(e.name.empty() ? std::string("(no name)") : e.name);
            note(TextFormat("Event %ld of %zu", i + 1, events_.size()));
            int idx = int(std::find(eventNames_.begin(), eventNames_.end(), e.name) - eventNames_.begin());
            if (idx >= int(eventNames_.size())) {
                eventNames_.push_back(e.name);
                idx = int(eventNames_.size()) - 1;
            }
            if (ui_.dropdown("aname", row(), "Event", eventNames_, idx, 92)) {
                snapshot();
                e.name = eventNames_[size_t(idx)];
                dirty_ = statsDirty_ = true;
            }
            heading("When");
            double t = e.timeMs;
            if (ui_.stepper(row(), "Time (ms)", t, 1, 0, kNoTop, "%.3f")) {
                moveSelected(t - e.timeMs);
                break;
            }
            note(fmtClock(e.timeMs, 6) + TextFormat("   step %.4f", beatAt(e.timeMs) * 4.0));
            if (nudges()) break;
            size_t nFields = 0;
            const bool custom = edtools::eventFields(e.name, nFields) == nullptr;
            if (custom) {  // issue #102: which of its values is how long it lasts
                heading("How long");
                static const char* const kCodes[] = {"-", "v1s", "v2s", "v1t", "v2t"};
                static const std::vector<std::string> kLens{"At once", "Value 1, seconds", "Value 2, seconds", "Value 1, steps",
                                                            "Value 2, steps"};
                const std::string code = lengthCode(e.name);
                int li = 0;
                for (int q = 1; q < 5; ++q)
                    if (code == kCodes[q]) li = q;
                if (ui_.dropdown("alen", row(), "Its length", kLens, li, 92)) {
                    snapshot();
                    const std::string desc = describedCode(e.name);
                    // Only what differs from its description is written in the chart.
                    edtools::setEventLengthCode(songExtras_, e.name, kCodes[li] == (desc.empty() ? std::string("-") : desc) ? "" : kCodes[li]);
                    lenCache_.clear();
                    dirty_ = statsDirty_ = true;
                    edited();
                    break;
                }
                note(edtools::eventLengthCode(songExtras_, e.name).empty() && !describedCode(e.name).empty()
                         ? "As its description says; for every " + e.name
                         : "For every " + e.name + " of the chart");
            }
            const edtools::EventField* d = durField(e.name);
            const double endMs = std::max(e.timeMs, eventEndMs(e));
            if (d) {
                if (!custom) heading("How long");
                double len = endMs - e.timeMs;
                if (ui_.stepper(row(), "Length (ms)", len, snapMs, 0, kNoTop, "%.3f")) {
                    const psych::ChartEvent before = e;
                    setEventEnd(i, e.timeMs + std::max(0.0, len));
                    eventEdited(before);
                }
                double st = (beatAt(endMs) - beatAt(e.timeMs)) * 4.0;
                if (ui_.stepper(row(), "Length (steps)", st, snapBeats() * 4.0, 0, kNoTop, "%.4f")) {
                    const psych::ChartEvent before = e;
                    setEventEnd(i, msAtBeat(beatAt(e.timeMs) + std::max(0.0, st) / 4.0));
                    eventEdited(before);
                }
                double by = 0;
                bool merge = false;
                steps4(by, merge);
                if (by != 0) {
                    const psych::ChartEvent before = e;
                    setEventEnd(i, std::max(e.timeMs, endMs + by));
                    eventEdited(before);
                }
                note(std::string(d->label) + ": until " + fmtClock(endMs, 3));
                if (cur_ >= e.timeMs && cur_ <= endMs && endMs > e.timeMs)
                    note(TextFormat("The line is %.0f%% through it", (cur_ - e.timeMs) / (endMs - e.timeMs) * 100.0));
            }
            heading("What");
            const psych::ChartEvent before = e;
            if (drawEventFields(e.name, e.v1, e.v2, "aev", row)) eventEdited(before);
            if (ui_.text("aev1", row(), "Value 1", e.v1)) eventEdited(before);
            if (ui_.text("aev2", row(), "Value 2", e.v2)) eventEdited(before);
            drawEaseCurve(e, endMs, x, y, w);
            if (edtools::hasPosition(e.name)) {
                heading("Where");
                note("Drag the cross on the preview; CTRL + click");
                note("there puts a new one at the line.");
            }
            drawEventHelp(e.name, y);
            if (ui_.button(half(0), "Play it (P)")) playSelection();
            if (ui_.button(half(1), "Line to it")) {
                if (playing_) stopPlay();
                cur_ = e.timeMs;
            }
            y += 30 + gap;
            if (ui_.button(half(0), "Duplicate (Ctrl+D)")) {
                putAtLine(selectedEvents());
                break;
            }
            if (ui_.button(half(1), "Remove (DEL)")) {
                advDelete();
                break;
            }
            y += 30 + gap;
        } else if (advSel_.size() > 1) {
            double a = 1e300, b = -1e300;
            for (long i : advSel_) {
                a = std::min(a, events_[size_t(i)].timeMs);
                b = std::max(b, std::max(events_[size_t(i)].timeMs, eventEndMs(events_[size_t(i)])));
            }
            heading(TextFormat("%zu events selected", advSel_.size()));
            note("From " + fmtClock(a, 3) + " to " + fmtClock(b, 3));
            heading("When");
            if (nudges()) break;
            long withLen = -1;  // the first that has a length: all of them that have one get its length
            for (long i : advSel_)
                if (durField(events_[size_t(i)].name)) {
                    withLen = i;
                    break;
                }
            if (withLen >= 0) {
                heading("How long");
                const psych::ChartEvent& f = events_[size_t(withLen)];
                const double len0 = std::max(f.timeMs, eventEndMs(f)) - f.timeMs;
                double len = len0;
                double by = 0;
                bool merge = false;
                if (ui_.stepper(row(), "Length (ms)", len, snapMs, 0, kNoTop, "%.3f")) by = std::max(0.0, len) - len0;
                const bool typed = by != 0 || len != len0;
                steps4(by, merge);
                if (typed || by != 0) {
                    const double now = app().now;
                    if (!(merge && now - nudgeAt_ < 0.6)) snapshot();
                    nudgeAt_ = merge ? now : -10;
                    for (long i : advSel_) {
                        const psych::ChartEvent& g = events_[size_t(i)];
                        if (!durField(g.name)) continue;
                        const double l = typed ? std::max(0.0, len) : std::max(g.timeMs, eventEndMs(g)) - g.timeMs + by;
                        setEventEnd(i, g.timeMs + std::max(0.0, l));
                    }
                }
                note("Each one that has a length");
            }
            if (ui_.button(row(), "Spread them evenly")) {
                spreadSelection();
                break;
            }
            if (ui_.button(row(), "The first one's values to all")) {
                snapshot();
                const psych::ChartEvent& f = events_[size_t(advSel_.front())];
                for (long i : advSel_)
                    if (events_[size_t(i)].name == f.name) {
                        events_[size_t(i)].v1 = f.v1;
                        events_[size_t(i)].v2 = f.v2;
                    }
                dirty_ = statsDirty_ = true;
            }
            if (ui_.button(half(0), "Play them (P)")) playSelection();
            if (ui_.button(half(1), "Frame them (F)")) frameSelection();
            y += 30 + gap;
            if (ui_.button(half(0), "Duplicate (Ctrl+D)")) {
                putAtLine(selectedEvents());
                break;
            }
            if (ui_.button(half(1), "Remove (DEL)")) {
                advDelete();
                break;
            }
            y += 30 + gap;
        } else {
            heading("A new event");
            if (eventIdx_ >= int(eventNames_.size())) eventIdx_ = 0;
            ui_.dropdown("anew", row(), "Event", eventNames_, eventIdx_, 92);
            ui_.text("anewname", row(), "Or a name", advNewName_);
            const std::string name =
                !advNewName_.empty() ? advNewName_ : eventNames_.empty() ? std::string("Hey!") : eventNames_[size_t(eventIdx_)];
            drawEventFields(name, eventV1_, eventV2_, "anf", row);
            ui_.text("anv1", row(), "Value 1", eventV1_);
            ui_.text("anv2", row(), "Value 2", eventV2_);
            drawEventHelp(name, y);
            if (ui_.button(row(), "Add at the line")) {
                psych::ChartEvent e;
                e.name = name;
                e.v1 = eventV1_;
                e.v2 = eventV2_;
                putAtLine({e});
            }
            heading("The timeline");
            note("Click a clip: select it (SHIFT: more).");
            note("Drag it: when; drag its end: how long.");
            note("Double click a track: a new one there.");
            note("Right click: remove. ALT: off the snap.");
            note("Scripts (top): drag them, or their ends.");
            note("CTRL + wheel: zoom, down to 1 us a pixel.");
            note("P: play the selected, looped. F1: keys.");
        }
        } while (false);
        ui_.endClip();
        scrollView(view, y + inspScroll_ - (view.y + 4), inspScroll_, inspDrag_, inspGrab_);
    }

    // The timeline: the ruler, the song (its sections' camera, waveform and
    // notes), and a track of clips for each event name.
    void drawTimeline(bool live) {
        tlCache();
        tlValidate();
        tlClamp();
        const float x0 = tlX0(), x1 = tlX1(), top = tlTop(), songY = tlSongY(), rowsY = tlRowsY(), rowsH = tlRowsH();
        const Vector2 m = ui_.mouse;
        const bool down = IsMouseButtonDown(MOUSE_BUTTON_LEFT);
        const bool ctrl = ui_.in && (ui_.in->isDown(KEY_LEFT_CONTROL) || ui_.in->isDown(KEY_RIGHT_CONTROL));
        const bool shift = ui_.in && (ui_.in->isDown(KEY_LEFT_SHIFT) || ui_.in->isDown(KEY_RIGHT_SHIFT));
        const bool alt = ui_.in && (ui_.in->isDown(KEY_LEFT_ALT) || ui_.in->isDown(KEY_RIGHT_ALT));
        DrawRectangleRounded({8, top, gfx::W - 16, gfx::H - 8 - top}, 0.02f, 6, kPanel);
        // The tracks: the song's own scripts first (issue #102: when each one
        // runs), then one for each event name.
        const int nS = int(scriptClips_.size()), nRows = int(tlNames_.size()), nAll = nS + nRows;
        const float shownRows = std::floor(rowsH / kTlRowH);
        const float maxRows = std::max(0.0f, float(nAll) - shownRows);
        const bool over = live && m.x >= 8 && m.x <= gfx::W - 8 && m.y >= top && m.y <= gfx::H - 8;
        const float grab = platform::touchFirst() ? 12.0f : 5.0f;  // how near a clip's end grabs it (a finger: nearer)
        static const Color kScriptInk{140, 220, 255, 255};
        // The wheel: in time; CTRL (or over the ruler) zooms; SHIFT (or over the names) the tracks.
        if (over && ui_.wheel != 0 && !ui_.used) {
            if (m.x < x0 || shift) tlRowScroll_ -= ui_.wheel * 2;
            else if (ctrl || m.y < songY) tlZoomAt(std::pow(1.25, double(ui_.wheel)), clampv(m.x, x0, x1));
            else {
                tlStart_ -= double(ui_.wheel) * 90.0 / tlPpm_;
                tlClamp();
            }
            ui_.used = true;
        }
        tlRowScroll_ = clampv(tlRowScroll_, 0.0f, maxRows);
        // Dragging near an edge carries the timeline along.
        if (tlDrag_ == 1 || tlDrag_ == 2 || tlDrag_ == 4 || tlDrag_ >= 7) {
            if (m.x > x1 - 14) tlStart_ += 10.0 / tlPpm_;
            else if (m.x < x0 + 14) tlStart_ -= 10.0 / tlPpm_;
            tlClamp();
        }
        const double t0 = tlStart_, t1 = tlMs(x1);
        const Vector2 o = gfx::canvasOrigin();
        const float cs = gfx::canvasScale();
        auto clipTo = [&](float ax, float ay, float aw, float ah) {
            BeginScissorMode(int(o.x + ax * cs), int(o.y + ay * cs), int(std::max(0.0f, aw) * cs), int(std::max(0.0f, ah) * cs));
        };
        // ---- ruler
        DrawRectangleRec({x0, top + 2, x1 - x0, kTlRulerH - 2}, Color{22, 16, 36, 255});
        clipTo(x0, top, x1 - x0, gfx::H - top);
        {
            static const double nice[] = {0.001, 0.002, 0.005, 0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1, 2, 5, 10, 20, 50, 100, 200, 500,
                                          1000, 2000, 5000, 10000, 15000, 30000, 60000, 120000, 300000, 600000};
            const double want = 96.0 / tlPpm_;
            double step = nice[std::size(nice) - 1];
            for (double s : nice)
                if (s >= want) {
                    step = s;
                    break;
                }
            const int dec = step >= 1000 ? 0 : step >= 1 ? 3 : std::min(6, 3 + int(std::ceil(-std::log10(step) - 1e-9)));
            const long long k0 = (long long)std::floor(t0 / step), k1 = (long long)std::ceil(t1 / step);
            for (long long k = k0; k <= k1 && k - k0 < 400; ++k) {
                const double t = double(k) * step;
                const float x = tlX(t);
                DrawRectangleRec({x, top + kTlRulerH - 9, 1, 9}, kDim);
                for (int q = 1; q < 5; ++q) DrawRectangleRec({tlX(t + step * q / 5.0), top + kTlRulerH - 4, 1, 4}, gfx::fade(kDim, 0.5f));
                gfx::text(FontId::Ui, fmtClock(t, dec), x + 3, top + 3, 13, kDim);
            }
        }
        if (advLoop_ && loopB_ > loopA_) {
            const float a = tlX(loopA_), b = tlX(loopB_);
            DrawRectangleRec({a, top + 2, b - a, kTlRulerH - 2}, Color{255, 214, 120, 50});
            DrawRectangleRec({a, top + 2, 2, kTlRulerH - 2}, kAccent);
            DrawRectangleRec({b - 2, top + 2, 2, kTlRulerH - 2}, kAccent);
        }
        // ---- the song: the sections' camera, the waveform, the notes
        DrawRectangleRec({x0, songY, x1 - x0, kTlSongH}, Color{14, 10, 24, 255});
        drawTimelineGrid(songY, gfx::H - 8 - songY, t0, t1);
        drawSongStrip(songY, t0, t1);
        EndScissorMode();
        // ---- tracks: their names on the left, their clips on the right
        const int firstRow = int(tlRowScroll_);
        auto rowY = [&](int r) { return rowsY + (float(r) - tlRowScroll_) * kTlRowH; };
        clipTo(8, rowsY, gfx::W - 16, rowsH);
        for (int d = firstRow; d < nAll && rowY(d) < rowsY + rowsH; ++d) {
            const float y = rowY(d);
            if (d % 2 == 0) DrawRectangleRec({x0, y, x1 - x0, kTlRowH}, Color{255, 255, 255, 8});
            if (d < nS) {  // a script: its file
                DrawRectangleRec({10, y + 1, kTlLabelW - 4, kTlRowH - 2}, Color{16, 32, 42, 255});
                DrawRectangleRec({10, y + 1, 4, kTlRowH - 2}, kScriptInk);
                clipTo(16, std::max(rowsY, y), kTlLabelW - 10, kTlRowH);
                gfx::text(FontId::Ui, scriptClips_[size_t(d)].file, 18, y + 4, 15, kScriptInk);
                clipTo(8, rowsY, gfx::W - 16, rowsH);
                continue;
            }
            const int r = d - nS;
            DrawRectangleRec({10, y + 1, kTlLabelW - 4, kTlRowH - 2}, Color{30, 22, 48, 255});
            DrawRectangleRec({10, y + 1, 4, kTlRowH - 2}, tlColours_[size_t(r)]);
            clipTo(16, std::max(rowsY, y), kTlLabelW - 44, kTlRowH);
            gfx::text(FontId::Ui, tlNames_[size_t(r)].empty() ? "(no name)" : tlNames_[size_t(r)], 18, y + 4, 15, kInk);
            clipTo(8, rowsY, gfx::W - 16, rowsH);
            gfx::text(FontId::Ui, shortCount(Count(tlCounts_[size_t(r)])), kTlLabelW - 24, y + 6, 12, kDim, Align::Right);
            const Rectangle plus{kTlLabelW - 18, y + 3, 18, kTlRowH - 6};
            if (live && ui_.button(plus, "+")) {  // one more at the line, like the last one before it
                const double at = advSnap_ ? msAtBeat(snapBeat(beatAt(cur_))) : cur_;
                advInsert({likeNeighbour(tlNames_[size_t(r)], at)});
                EndScissorMode();
                return;  // the events changed: drawn again next frame
            }
        }
        if (nS > 0 && nRows > 0) {  // a line between the scripts and the events
            const float ly = rowY(nS);
            if (ly > rowsY && ly < rowsY + rowsH) DrawRectangleRec({10, ly - 1, gfx::W - 30, 1}, Color{110, 200, 230, 90});
        }
        // The clips on screen: those not selected in time order, then the selected ones (on top).
        struct Clip {
            long i;
            float xa, xb;
            int row;  // the track on screen (the scripts' come first)
            bool sel;
        };
        std::vector<Clip> clips;
        const double moveBy = tlDrag_ == 1 ? tlDeltaMs_ : 0.0;
        {
            const auto lo = std::lower_bound(events_.begin(), events_.end(), t0 - tlLongest_ - 1.0,
                                             [](const psych::ChartEvent& e, double v) { return e.timeMs < v; });
            const auto hi = std::upper_bound(events_.begin(), events_.end(), t1 + 1.0,
                                             [](double v, const psych::ChartEvent& e) { return v < e.timeMs; });
            const int lastRow = std::min(nAll - 1, firstRow + int(shownRows) + 1);
            std::vector<float> lastX(size_t(std::max(1, nAll)), -1e9f);
            for (auto it = lo; it < hi; ++it) {
                const long i = long(it - events_.begin());
                const int r = nS + tlRow_[size_t(i)];
                if (r < firstRow || r > lastRow || tlSelected(i)) continue;
                const float xa = tlX(it->timeMs), xb = tlX(tlEnd_[size_t(i)]);
                if (xb < x0 - 8) continue;
                if (xb - xa < 2 && xa - lastX[size_t(r)] < 1.0f) continue;  // the same pixel as the one before
                lastX[size_t(r)] = xa;
                clips.push_back({i, xa, xb, r, false});
            }
            for (long i : advSel_) {
                double ta = events_[size_t(i)].timeMs + moveBy, tb = tlEnd_[size_t(i)] + moveBy;
                if (tlDrag_ == 2 && i == tlStretch_) tb = tlStretchEnd_;
                const int r = nS + tlRow_[size_t(i)];
                if (r < firstRow || r > lastRow) continue;
                const float xa = tlX(ta), xb = tlX(tb);
                if (xb < x0 - 8 || xa > x1 + 8) continue;
                clips.push_back({i, xa, xb, r, true});
            }
        }
        // Room for each clip's words: up to the next clip of its track.
        std::vector<float> room(clips.size(), 160.0f);
        {
            std::vector<float> next(size_t(std::max(1, nAll)), 1e9f);
            for (size_t k = clips.size(); k-- > 0;) {
                if (clips[k].sel) continue;
                room[k] = next[size_t(clips[k].row)] - clips[k].xa - 12;
                next[size_t(clips[k].row)] = clips[k].xa;
            }
        }
        // A script's clip on screen: from its start to its end (at least a grip wide).
        auto scriptX = [&](const ScriptClip& c, float& xa, float& xb) {
            xa = tlX(c.startMs);
            xb = std::max(tlX(scriptEnd(c)), xa + 8);
        };
        // The end of an event that has a length, to drag: past its diamond when it is short.
        auto endGrip = [&](const Clip& c) { return std::max(c.xb, c.xa + 8 + grab); };
        // The mouse over a clip, its end (a length to drag), a script's clip (1
        // its body, 2 its start, 3 its end), or a track's empty space.
        long hotClip = -1;
        bool hotEnd = false;
        int hotRow = -1, hotScript = -1, hotPart = 0;
        bool onScripts = false;
        if (live && m.x >= x0 - grab && m.x <= x1 + grab && m.y >= rowsY && m.y < rowsY + rowsH) {
            const int d = int(std::floor((m.y - rowsY) / kTlRowH + tlRowScroll_));
            if (d >= 0 && d < nS) {
                onScripts = true;
                float xa = 0, xb = 0;
                scriptX(scriptClips_[size_t(d)], xa, xb);
                const float reach = std::min(grab, (xb - xa) * 0.3f);  // the ends' grips inside it: the body keeps the middle
                if (m.x >= xa - grab && m.x <= xb + grab) {
                    hotScript = d;
                    hotPart = m.x < xa + reach ? 2 : m.x > xb - reach ? 3 : 1;
                }
            } else if (d >= nS && d < nAll) {
                hotRow = d - nS;
            }
            for (size_t k = clips.size(); hotRow >= 0 && k-- > 0;) {
                const Clip& c = clips[k];
                if (c.row != nS + hotRow) continue;
                if (tlHasLen_[size_t(hotRow)]) {
                    const float ex = endGrip(c);
                    if (m.x >= ex - grab && m.x <= ex + grab) {
                        hotClip = c.i;
                        hotEnd = true;
                        break;
                    }
                }
                if (m.x >= c.xa - 6 && m.x <= std::max(c.xa + 6, c.xb)) {
                    hotClip = c.i;
                    break;
                }
            }
        }
        // ---- the clips
        clipTo(x0, rowsY, x1 - x0, rowsH);
        for (int d = std::max(0, firstRow); d < nS && rowY(d) < rowsY + rowsH; ++d) {  // the scripts
            const ScriptClip& c = scriptClips_[size_t(d)];
            float xa = 0, xb = 0;
            scriptX(c, xa, xb);
            if (xb < x0 - 8 || xa > x1 + 8) continue;
            const float y = rowY(d) + 3, h = kTlRowH - 6;
            const bool sel = scriptSel_ == d, hot = hotScript == d;
            const bool on = cur_ >= c.startMs && cur_ <= scriptEnd(c);
            const bool never = c.endMs >= 0 && c.endMs <= c.startMs;  // the game never runs it
            const Rectangle body{xa, y, xb - xa, h};
            DrawRectangleRounded(body, 0.35f, 4, gfx::fade(kScriptInk, never ? 0.18f : sel ? 0.8f : on ? 0.6f : 0.42f));
            if (sel || hot || on) DrawRectangleRoundedLinesEx(body, 0.35f, 4, sel ? 2.0f : 1.0f, sel ? kAccent : WHITE);
            // Its grips: the start and the end, each to drag.
            const Color gs = hot && hotPart == 2 ? kAccent : gfx::fade(WHITE, 0.75f), ge = hot && hotPart == 3 ? kAccent : gfx::fade(WHITE, 0.75f);
            DrawRectangleRounded({xa + 1, y + 3, 3, h - 6}, 1.0f, 2, gs);
            DrawRectangleRounded({xb - 4, y + 3, 3, h - 6}, 1.0f, 2, ge);
            if (c.endMs < 0 && xb >= x0 && xb <= x1)  // to the song's end: an arrow on it
                DrawTriangle({xb + 2, y + 3}, {xb + 2, y + h - 3}, {xb + 8, y + h * 0.5f}, ge);
            const std::string words = never ? c.file + "  (never runs)" : c.file;
            const float lx = std::max(x0, xa + 8), lr = std::min(xb - 6, x1);
            if (lr - lx >= 24) {
                clipTo(lx, rowsY, lr - lx, rowsH);
                gfx::text(FontId::Ui, words, lx + 1, y + 1, 14, sel ? WHITE : Color{10, 24, 32, 255});
                clipTo(x0, rowsY, x1 - x0, rowsH);
            }
        }
        for (size_t k = 0; k < clips.size(); ++k) {
            const Clip& c = clips[k];
            const psych::ChartEvent& e = events_[size_t(c.i)];
            const int r = c.row - nS;
            const float y = rowY(c.row) + 3, h = kTlRowH - 6, cy = y + h * 0.5f;
            const Color col = tlColours_[size_t(r)];
            const double ta = e.timeMs + (c.sel ? moveBy : 0.0);
            const bool on = cur_ >= ta && cur_ <= ta + (tlEnd_[size_t(c.i)] - e.timeMs) && tlEnd_[size_t(c.i)] > e.timeMs;
            const bool hot = c.i == hotClip;
            const bool hasLen = tlHasLen_[size_t(r)] != 0;
            if (c.xb - c.xa >= 3) {  // its length
                const Rectangle body{c.xa, y, c.xb - c.xa, h};
                DrawRectangleRounded(body, 0.35f, 4, gfx::fade(col, c.sel ? 0.85f : on ? 0.7f : 0.5f));
                if (c.sel || hot || on) DrawRectangleRoundedLinesEx(body, 0.35f, 4, c.sel ? 2.0f : 1.0f, c.sel ? kAccent : WHITE);
            }
            // Its end to drag: on the clip, else (short, selected or under the mouse) just past its diamond.
            if (hasLen && (c.xb - c.xa >= 8 + grab || c.sel || hot)) {
                const float ex = endGrip(c);
                DrawRectangleRounded({ex - 4, y + 3, 3, h - 6}, 1.0f, 2, hot && hotEnd ? kAccent : gfx::fade(WHITE, 0.7f));
            }
            // its time: a diamond, exactly there
            DrawPoly({c.xa, cy}, 4, 7, 0, c.sel ? kAccent : col);
            DrawPolyLinesEx({c.xa, cy}, 4, 7, 0, 1.2f, c.sel || hot ? WHITE : Color{20, 14, 32, 255});
            const float rw = std::min(room[k], c.sel ? 220.0f : 1e9f);
            if (rw >= 26) {
                // Dark words over the clip's body, light ones past it (on the track).
                const std::string words = e.v1.empty() && e.v2.empty() ? e.name : e.v2.empty() ? e.v1 : e.v1 + " | " + e.v2;
                const float lx = std::max(x0, c.xa + 9), lr = std::min(c.xa + 9 + rw, x1);
                const float br = c.xb - c.xa >= 3 ? clampv(c.xb, lx, lr) : lx;
                if (br > lx) {
                    clipTo(lx, rowsY, br - lx, rowsH);
                    gfx::text(FontId::Ui, words, c.xa + 10, y + 1, 14, c.sel ? WHITE : Color{20, 14, 32, 255});
                }
                if (lr > br) {
                    clipTo(br, rowsY, lr - br, rowsH);
                    gfx::text(FontId::Ui, words, c.xa + 10, y + 1, 14, c.sel ? WHITE : Color{215, 205, 238, 255});
                }
                clipTo(x0, rowsY, x1 - x0, rowsH);
            }
        }
        EndScissorMode();
        // ---- the line (playhead)
        if (const float px = tlX(cur_); px >= x0 && px <= x1) {
            DrawRectangleRec({px - 1, top + 2, 2, gfx::H - 10 - top}, kAccent);
            DrawTriangle({px - 7, top + 2}, {px, top + 11}, {px + 7, top + 2}, kAccent);
        }
        // The zoom, over the track names.
        gfx::text(FontId::Ui, tlPpm_ >= 1 ? TextFormat("1 px = %.3f ms", 1.0 / tlPpm_) : TextFormat("1 px = %.1f ms", 1.0 / tlPpm_), 14,
                  top + 4, 13, kDim);
        gfx::text(FontId::Ui, "song", 14, songY + 10, 14, kDim);
        // A scroll bar for the tracks when they do not all fit.
        if (maxRows > 0) {
            const Rectangle bar{gfx::W - 16, rowsY, 6, rowsH};
            const float th = std::max(20.0f, rowsH * shownRows / float(nAll));
            DrawRectangleRounded(bar, 1.0f, 4, Color{36, 28, 56, 255});
            DrawRectangleRounded({bar.x, bar.y + (rowsH - th) * tlRowScroll_ / maxRows, bar.width, th}, 1.0f, 4, Color{150, 120, 220, 255});
        }
        if (nRows == 0 && rowY(nS) < rowsY + rowsH - 20)
            gfx::text(FontId::Ui, "No events yet: add one in the inspector, or double click here.", (x0 + x1) * 0.5f, rowY(nS) + 30, 16,
                      kDim, Align::Center);

        // ---- the mouse
        const double now = app().now;
        const bool dbl = ui_.click && now - tlClickAt_ < 0.35 && vdist(m, tlClickPos_) < 5;
        if (live && ui_.click && !ui_.used) {
            tlClickAt_ = now;
            tlClickPos_ = m;
        }
        if (live && ui_.click && !ui_.used && tlDrag_ == 0) {
            if (m.x >= x0 && m.x <= x1 && m.y >= top && m.y < rowsY) {  // the ruler and the song: the line
                tlDrag_ = 3;
                if (playing_) stopPlay();
                ui_.used = true;
            } else if (hotScript >= 0) {  // a script: selected; dragged, when it runs
                ui_.used = true;
                const ScriptClip& c = scriptClips_[size_t(hotScript)];
                if (dbl) {  // a double click: the line to its start
                    if (playing_) stopPlay();
                    cur_ = c.startMs;
                } else {
                    scriptSelect(hotScript);
                    tlDrag_ = 6 + hotPart;  // 7 moved, 8 its start, 9 its end
                    scriptDragIdx_ = hotScript;
                    scriptDragA_ = c.startMs;
                    scriptDragB_ = c.endMs;
                    tlGrabMs_ = tlMs(m.x);
                    tlGrabX_ = m.x;
                    tlMoved_ = false;
                }
            } else if (m.x >= x0 && m.x <= x1 && m.y >= rowsY && m.y < rowsY + rowsH) {
                ui_.used = true;
                if (hotClip >= 0 && dbl) {  // a double click on a clip: the line to it
                    if (playing_) stopPlay();
                    cur_ = events_[size_t(hotClip)].timeMs;
                } else if (hotClip >= 0 && shift) {
                    tlSelect(hotClip, true);
                } else if (hotClip >= 0) {
                    if (!tlSelected(hotClip)) tlSelect(hotClip, false);
                    else selEvent_ = hotClip;
                    if (hotEnd) {
                        tlDrag_ = 2;
                        tlStretch_ = hotClip;
                        tlStretchEnd_ = tlEnd_[size_t(hotClip)];
                    } else {
                        tlDrag_ = 1;
                        tlGrabMs_ = tlMs(m.x);
                        tlGrabX_ = m.x;
                        tlPrimaryT_ = events_[size_t(hotClip)].timeMs;
                        tlDeltaMs_ = 0;
                        tlMoved_ = false;
                        tlSelMin_ = 1e300;
                        for (long i : advSel_) tlSelMin_ = std::min(tlSelMin_, events_[size_t(i)].timeMs);
                    }
                } else if (dbl && !onScripts) {  // a double click on empty space: a new event there
                    const double at = tlSnap(std::max(0.0, tlMs(m.x)), alt);
                    psych::ChartEvent e;
                    if (hotRow >= 0) {
                        e = likeNeighbour(tlNames_[size_t(hotRow)], at);
                    } else {
                        e.name = !advNewName_.empty() ? advNewName_ : eventNames_.empty() ? std::string("Hey!") : eventNames_[size_t(eventIdx_)];
                        e.v1 = eventV1_;
                        e.v2 = eventV2_;
                        e.timeMs = at;
                    }
                    advInsert({e});
                    return;
                } else {  // a box to select
                    tlDrag_ = 4;
                    tlBox_ = m;
                    if (!shift) tlUnselect();
                }
            }
        }
        if (live && ui_.rclick && hotClip >= 0) {  // right click: removed (with the others selected, when it is one of them)
            if (!tlSelected(hotClip)) tlSelect(hotClip, false);
            advDelete();
            ui_.rclick = false;
            return;
        }
        // Drags
        if (tlDrag_ == 3) {
            cur_ = std::max(0.0, tlMs(clampv(m.x, x0, x1)));
            if (!down) tlDrag_ = 0;
        } else if (tlDrag_ == 1) {
            double raw = tlMs(m.x) - tlGrabMs_;
            if (!tlMoved_ && std::fabs(m.x - tlGrabX_) < 3) raw = 0;  // a click is not a move
            else tlMoved_ = true;
            const double want = tlSnap(tlPrimaryT_ + raw, alt);
            tlDeltaMs_ = std::max(want - tlPrimaryT_, -tlSelMin_);
            if (!down) {
                tlDrag_ = 0;
                const double by = tlDeltaMs_;
                tlDeltaMs_ = 0;
                if (tlMoved_ && by != 0) {
                    moveSelected(by);
                    return;  // the events are in a new order
                }
            }
        } else if (tlDrag_ == 2) {
            if (tlStretch_ >= 0 && size_t(tlStretch_) < events_.size()) {
                tlStretchEnd_ = std::max(events_[size_t(tlStretch_)].timeMs, tlSnap(tlMs(m.x), alt));
                if (!down) {
                    tlDrag_ = 0;
                    snapshot();
                    setEventEnd(tlStretch_, tlStretchEnd_);
                }
            } else {
                tlDrag_ = 0;
            }
        } else if (tlDrag_ >= 7 && tlDrag_ <= 9) {  // a script: shown where it goes, set when let go
            if (scriptDragIdx_ < 0 || scriptDragIdx_ >= nS) {
                tlDrag_ = 0;
            } else {
                ScriptClip& c = scriptClips_[size_t(scriptDragIdx_)];
                const double song = songLength(), at = tlMs(m.x);
                if (!tlMoved_ && std::fabs(m.x - tlGrabX_) < 3) {  // a click is not a drag
                    c.startMs = scriptDragA_;
                    c.endMs = scriptDragB_;
                } else {
                    tlMoved_ = true;
                    if (tlDrag_ == 7) {
                        const double a = std::max(0.0, tlSnap(scriptDragA_ + (at - tlGrabMs_), alt)), by = a - scriptDragA_;
                        c.startMs = a;
                        c.endMs = scriptDragB_ < 0 ? -1.0 : scriptDragB_ + by;
                    } else if (tlDrag_ == 8) {
                        const double limit = scriptDragB_ < 0 ? std::max(song, 0.0) : scriptDragB_;
                        c.startMs = clampv(tlSnap(at, alt), 0.0, limit);
                    } else {
                        const double b = tlSnap(at, alt);
                        c.endMs = b >= song - 0.5 ? -1.0 : std::max(c.startMs + 1.0, b);  // past the song's end: with it
                    }
                }
                if (!down) {
                    tlDrag_ = 0;
                    const double a = c.startMs, b = c.endMs;
                    c.startMs = scriptDragA_;
                    c.endMs = scriptDragB_;
                    if (tlMoved_) setScriptSpan(scriptDragIdx_, a, b);
                    scriptDragIdx_ = -1;
                }
            }
        } else if (tlDrag_ == 4) {
            const Rectangle b{std::min(tlBox_.x, m.x), std::min(tlBox_.y, m.y), std::fabs(m.x - tlBox_.x), std::fabs(m.y - tlBox_.y)};
            DrawRectangleRec(b, Color{255, 214, 120, 40});
            DrawRectangleLinesEx(b, 1.0f, kAccent);
            if (!down) {
                tlDrag_ = 0;
                const double ta = tlMs(std::max(x0, b.x)), tb = tlMs(std::min(x1, b.x + b.width));
                const int ra = int(std::floor((b.y - rowsY) / kTlRowH + tlRowScroll_)) - nS;
                const int rb = int(std::floor((b.y + b.height - rowsY) / kTlRowH + tlRowScroll_)) - nS;
                const auto lo = std::lower_bound(events_.begin(), events_.end(), ta - tlLongest_ - 1.0,
                                                 [](const psych::ChartEvent& e, double v) { return e.timeMs < v; });
                for (auto it = lo; it != events_.end() && it->timeMs <= tb; ++it) {
                    const long i = long(it - events_.begin());
                    const int r = tlRow_[size_t(i)];
                    if (r < ra || r > rb || tlEnd_[size_t(i)] < ta) continue;
                    if (!tlSelected(i)) advSel_.insert(std::lower_bound(advSel_.begin(), advSel_.end(), i), i);
                }
                selEvent_ = advSel_.empty() ? -1 : advSel_.front();
                if (!advSel_.empty()) scriptSel_ = -1;
            }
        }
        // What the clip under the mouse is.
        std::string tip;
        if (hotClip >= 0 && tlDrag_ == 0) {
            const psych::ChartEvent& e = events_[size_t(hotClip)];
            tip = e.name + "  " + fmtClock(e.timeMs, tlDecimals());
            if (tlEnd_[size_t(hotClip)] > e.timeMs) tip += " to " + fmtClock(tlEnd_[size_t(hotClip)], tlDecimals());
            if (!e.v1.empty() || !e.v2.empty()) tip += "  (" + e.v1 + (e.v2.empty() ? "" : " | " + e.v2) + ")";
            if (hotEnd) tip += "  - drag: how long";
        } else if (hotScript >= 0 && (tlDrag_ == 0 || tlDrag_ >= 7)) {
            const ScriptClip& c = scriptClips_[size_t(hotScript)];
            const int part = tlDrag_ >= 7 ? tlDrag_ - 6 : hotPart;
            tip = c.file + "  " + fmtClock(c.startMs, tlDecimals()) + " to " +
                  (c.endMs < 0 ? std::string("the song's end") : fmtClock(c.endMs, tlDecimals()));
            tip += part == 2 ? "  - drag: when it starts" : part == 3 ? "  - drag: when it stops" : "  - drag: when it runs";
        }
        if (!tip.empty()) {
            const float tw = gfx::measure(FontId::Ui, tip, 15).x + 16;
            const float tx = clampv(m.x + 14, 8.0f, gfx::W - 8 - tw), ty = std::max(top + 2, m.y - 30);
            DrawRectangleRounded({tx, ty, tw, 24}, 0.3f, 4, Color{6, 4, 12, 240});
            DrawRectangleRoundedLinesEx({tx, ty, tw, 24}, 0.3f, 4, 1.0f, kAccent);
            gfx::text(FontId::Ui, tip, tx + 8, ty + 4, 15, kInk);
        }
    }

    // Sections, beats, steps and the snap under the song and the tracks, as fine as the zoom shows.
    void drawTimelineGrid(float y, float h, double t0, double t1) {
        const double beatPx = 60000.0 / bpmAt(std::max(0.0, t0)) * tlPpm_;
        const double b0 = std::floor(beatAt(std::max(0.0, t0))), b1 = std::ceil(beatAt(std::max(0.0, t1)));
        if (beatPx >= 5 && b1 - b0 < 3000) {
            const double sub = snapBeats();
            const bool snaps = beatPx * sub >= 8;
            for (double b = b0; b <= b1; b += 1) {
                const float x = tlX(msAtBeat(b));
                DrawRectangleRec({x, y, 1, h}, Color{255, 255, 255, 22});
                if (snaps)
                    for (double s = sub; s < 1 - 1e-9; s += sub) DrawRectangleRec({tlX(msAtBeat(b + s)), y, 1, h}, Color{255, 255, 255, 9});
            }
        }
        const int s0 = sectionAt(std::max(0.0, t0)), s1 = sectionAt(std::max(0.0, t1)) + 1;
        const double secPx = (sectionStart(s0 + 1) - sectionStart(s0)) * tlPpm_;
        const int every = secPx >= 4 ? 1 : int(std::ceil(4.0 / std::max(1e-9, secPx)));
        for (int s = s0 - s0 % every; s <= s1; s += every) {
            const float x = tlX(sectionStart(s));
            DrawRectangleRec({x, y, 1, h}, Color{200, 170, 255, 70});
            if (secPx * every >= 40) gfx::text(FontId::Ui, TextFormat("%d", s), x + 3, y + kTlSongH - 13, 11, gfx::fade(kDim, 0.8f));
        }
    }

    // The song under the tracks: whose the camera is each section, the
    // instrumental's waveform (each sample, zoomed far enough), the notes.
    void drawSongStrip(float y, double t0, double t1) {
        const float x0 = tlX0(), x1 = tlX1(), h = kTlSongH;
        // The sections' camera: the player, the opponent, the girlfriend.
        {
            const int s0 = sectionAt(std::max(0.0, t0)), s1 = sectionAt(std::max(0.0, t1));
            for (int s = s0; s <= s1 && s - s0 < 4000; ++s) {
                const EdSection* sec = s < int(sections_.size()) ? &sections_[size_t(s)] : nullptr;
                const Color c = !sec ? Color{80, 80, 90, 120} : sec->gf ? Color{255, 120, 200, 200} : sec->mustHit ? Color{90, 200, 255, 200}
                                                                                                                  : Color{255, 110, 110, 200};
                const float a = std::max(x0, tlX(sectionStart(s))), b = std::min(x1, tlX(sectionStart(s + 1)));
                if (b > a) DrawRectangleRec({a, y, b - a, 3}, c);
            }
        }
        const float mid = y + 4 + (h - 4) * 0.5f, half = (h - 6) * 0.5f;
        const double off = songOffset();
        const Wave* wv = waveFor(inst_ ? 0 : 1);
        const Pcm* p = wv && wv->pcm && !wv->pcm->data.empty() ? wv->pcm.get() : nullptr;
        const Color wc{120, 200, 255, 150};
        const double framesPerPx = Mixer::kRate / 1000.0 / tlPpm_;
        if (p && framesPerPx < 48) {
            const int ch = std::max(1, p->channels);
            const long long nf = (long long)p->frames();
            auto sample = [&](long long f) {
                long s = 0;
                for (int c = 0; c < ch; ++c) s += p->data[size_t(f) * size_t(ch) + size_t(c)];
                return float(s) / float(ch) / 32768.0f;
            };
            auto frameAt = [&](double ms) { return (ms - off) * Mixer::kRate / 1000.0; };
            if (framesPerPx < 1) {  // each sample, joined by lines (dots when far apart)
                const long long fa = std::max(0LL, (long long)std::floor(frameAt(t0)) - 1);
                const long long fb = std::min(nf - 1, (long long)std::ceil(frameAt(t1)) + 1);
                Vector2 prev{};
                for (long long f = fa; f <= fb; ++f) {
                    const Vector2 q{tlX(double(f) * 1000.0 / Mixer::kRate + off), mid - sample(f) * half};
                    if (f > fa) DrawLineEx(prev, q, 1.5f, Color{120, 200, 255, 200});
                    if (framesPerPx < 1.0 / 6) DrawCircleV(q, 2, Color{180, 230, 255, 230});
                    prev = q;
                }
            } else {
                for (float x = x0; x < x1; x += 1) {
                    const long long fa = (long long)std::floor(frameAt(tlMs(x))), fb = (long long)std::floor(frameAt(tlMs(x + 1)));
                    if (fb < 0 || fa >= nf) continue;
                    float lo = 1, hi = -1;
                    for (long long f = std::max(0LL, fa); f <= std::min(nf - 1, std::max(fa, fb)); ++f) {
                        const float s = sample(f);
                        lo = std::min(lo, s);
                        hi = std::max(hi, s);
                    }
                    DrawRectangleRec({x, mid - hi * half, 1, std::max(1.0f, (hi - lo) * half)}, wc);
                }
            }
        } else if (wv) {
            const edtools::Peaks* pk = &wv->peaks;
            const double binMs = double(pk->binFrames) * 1000.0 / Mixer::kRate;
            const long long nb = (long long)pk->lo.size();
            for (float x = x0; x < x1; x += 1) {
                const double ta = tlMs(x) - off, tb = tlMs(x + 1) - off;
                if (tb < 0) continue;
                const long long ba = (long long)std::floor(std::max(0.0, ta) / binMs);
                if (ba >= nb) break;
                const long long bb = std::min(nb - 1, std::max(ba, (long long)std::floor(tb / binMs)));
                int lo = 127, hi = -127;
                for (long long b = ba; b <= bb; ++b) {
                    lo = std::min<int>(lo, pk->lo[size_t(b)]);
                    hi = std::max<int>(hi, pk->hi[size_t(b)]);
                }
                if (hi >= lo) DrawRectangleRec({x, mid - hi / 127.0f * half, 1, std::max(1.0f, (hi - lo) / 127.0f * half)}, wc);
            }
        }
        // The notes: the opponent's above the middle, the player's under it
        // (how many there are, where there are too many to draw one by one).
        auto r = notesIn(t0, t1);
        const size_t count = size_t(r.second - r.first);
        if (count <= 6000) {
            float lastX[2] = {-1e9f, -1e9f};
            for (auto it = r.first; it != r.second; ++it) {
                const int side = it->col >= keys_ ? 1 : 0;
                const float x = tlX(it->t);
                if (it->len > 0) {
                    const float e = std::min(x1, tlX(it->t + it->len));
                    DrawRectangleRec({x, side ? mid + half * 0.7f : mid - half * 0.7f, e - x, 1}, Color{255, 255, 255, 60});
                }
                if (x - lastX[side] < 1.0f) continue;
                lastX[side] = x;
                DrawRectangleRec({x, side ? mid + half * 0.4f : mid - half, 2, half * 0.6f},
                                 side ? Color{120, 255, 200, 220} : Color{255, 140, 190, 220});
            }
        } else {
            std::vector<size_t> per(size_t(x1 - x0) + 1, 0);
            size_t peak = 1;
            auto it = r.first;
            for (size_t k = 0; k < per.size(); ++k) {
                const double tb = tlMs(x0 + float(k) + 1);
                const auto e = std::lower_bound(it, r.second, tb, [](const EdNote& n, double v) { return n.t < v; });
                per[k] = size_t(e - it);
                peak = std::max(peak, per[k]);
                it = e;
            }
            for (size_t k = 0; k < per.size(); ++k)
                if (per[k])
                    DrawRectangleRec({x0 + float(k), y + 4, 1, h - 4},
                                     Color{255, 230, 160, (unsigned char)(40 + 180 * std::min(1.0, double(per[k]) / double(peak)))});
        }
    }

    // ------------------------------------------------- FL Studio (SNIFF) --
    // The notes of an FL Studio pattern replace the chart's (undo brings them
    // back): the pattern named like this difficulty, else the first with notes
    // in SNIFF's lanes. Scores (.fsc) have no tempo: the chart's is kept.
    // What SNIFF reads: FL Studio projects and scores, and MIDI files (what FL
    // Studio Mobile's .flm songs export to).
    static bool isSniffFile(const std::string& f) {
        return endsWithI(f, ".flp") || endsWithI(f, ".fsc") || endsWithI(f, ".mid") || endsWithI(f, ".midi");
    }
    // One FL Studio file's chart: the pattern named like this difficulty,
    // else the first with notes in SNIFF's lanes.
    bool flpPart(const std::string& path, FlpProject& p, int& pattern, Chart& c, std::string& err) {
        if (!readFlpFile(path, p, err)) return false;
        pattern = -1;
        for (const FlpPattern& pat : p.patterns)
            if (equalsI(pat.name, diff_)) pattern = pat.number;
        return flpToChart(p, pattern, c, err, p.bpm > 0 ? 0.0 : bpmAt(0));
    }
    void importFlp(const std::string& path) {
        FlpProject p;
        std::string err;
        int pattern = -1;
        Chart c;
        if (!flpPart(path, p, pattern, c, err)) { flash("FL Studio: " + err); return; }
        loadFlpChart(c);
        flash(TextFormat("Imported %s notes from %s (%s, %.0f BPM)", fmtThousands((long long)c.notes.size()).c_str(),
                         pathStr(toPath(path).filename()).c_str(), flpPatternLabel(p, pattern < 0 ? flpChartPatterns(p, false).front() : pattern).c_str(),
                         c.bpmAt(0)));
    }
    // Several FL Studio files at once (issue #36: a chart split over 13
    // projects): one chart, the parts in their names' order (1, 2, ... 10),
    // put together as the JSON merging does - overlaid (each part the whole
    // song with some of its notes) or one after another (a part starting
    // again from 0 goes where the parts before it end) - as the FL Studio
    // panel says, Auto telling from the parts.
    void importFlpFiles(const std::vector<std::string>& files) {
        if (files.size() == 1) { importFlp(files[0]); return; }
        Chart all;
        std::string err;
        bool appended = false;
        if (!flpFilesToChart(files, diff_, bpmAt(0), flpMode_, all, err, &appended)) { flash("FL Studio: " + err); return; }
        loadFlpChart(all);
        flash(TextFormat("Imported %s notes from %d FL Studio files, %s (%.0f BPM)", fmtThousands((long long)all.notes.size()).c_str(),
                         int(files.size()), appended ? "one after another" : "overlaid", all.bpmAt(0)));
    }
    // A chart from FL Studio in place of the editor's notes (undo brings them back).
    void loadFlpChart(const Chart& c) {
        snapshot();
        keys_ = 4;
        sections_.clear();
        for (const SectionInfo& si : c.sections) {
            EdSection s;
            s.mustHit = si.mustHit;
            s.altAnim = si.alt;
            s.beats = si.beats;
            s.bpm = si.bpm;
            sections_.push_back(s);
        }
        notes_.clear();
        for (const Note& n : c.notes) {
            EdNote e;
            e.t = n.time;
            e.col = n.side ? keys_ + n.lane : n.lane;
            e.len = n.length;
            if (n.side == 1 && (n.flags & kFlagAlt)) e.type = typeId("Alt Animation");
            setStack(e, c.countOf(n));
            notes_.push_back(e);
        }
        sortNotes();
        rebuildStarts();
        dirty_ = statsDirty_ = true;
    }

    // ---------------------------------------------------------- EZ Spam --
    // JS Engine's "Note Spamming" tools, on the section under the line.
    // One step at the section's BPM, as JS Engine's 15000 / BPM.
    double sectionStepMs(int s) { return 15000.0 / std::max(1.0, section(s).bpm); }
    // Stretch, Shift and Duplicate act on the Spam tab's range (the section
    // under the line, the sections of the range, or the whole chart), each
    // note by the steps of its own section.
    void ezStretchNotes() {
        double a = 0, b = 0;
        spamSpan(a, b);
        snapshot();
        const size_t n = edtools::stretch(notes_, a, b, ezStretch_, grid());
        dirty_ = statsDirty_ = true;
        flash(TextFormat("Stretched %s notes x%.4g", fmtThousands((long long)n).c_str(), ezStretch_));
    }
    void ezShiftNotes() {
        double a = 0, b = 0;
        spamSpan(a, b);
        snapshot();
        const size_t n = edtools::shiftSteps(notes_, a, b, ezShift_, grid());
        dirty_ = statsDirty_ = true;
        flash(TextFormat("Shifted %s notes %.4g steps", fmtThousands((long long)n).c_str(), ezShift_));
    }
    void ezDuplicateNotes() {
        double a = 0, b = 0;
        spamSpan(a, b);
        snapshot();
        // Each copy "Steps to Shift By" further, as in JS Engine; as many as
        // memory holds (5,000,000 notes of the editor a click).
        const double dupes = std::floor(std::clamp(ezDupes_, 0.0, 9e15));
        const size_t n = edtools::duplicate(notes_, a, b, (long long)dupes, ezShift_, grid(), 5000000);
        dirty_ = statsDirty_ = true;
        flash(TextFormat("%s notes added%s", fmtThousands((long long)n).c_str(), n >= 5000000 ? " (5,000,000 at most a click)" : ""));
    }
    // EZ Spam Mode: a note placed at (t, col) brings Spam Count x Spam
    // Multiplier - 1 more, each 1/Multiplier step later and Scroll Amount
    // lanes over (wrapping round both sides' lanes).
    void ezPlaceSpam(const EdNote& first) {
        const double total = std::floor(ezCount_ * ezMult_) - 1;  // the notes after the first
        if (!(total >= 1) || ezMult_ <= 0) return;
        const double gap = sectionStepMs(sectionAt(first.t)) / ezMult_;
        const int cols = keys_ * 2;
        const long long shift = (long long)std::fmod(std::floor(ezScroll_), double(cols));
        // Note k (1..total) is gap * k after the first and k * shift lanes over:
        // a lane gets every period-th note, gap * period apart. The notes of a
        // lane less than a millisecond apart are one note stacking them all
        // (what the game plays anyway), so a click can place any number of
        // notes: what it adds is a note a millisecond a lane at most.
        const long long g = std::gcd((shift % cols + cols) % cols == 0 ? cols : (shift % cols + cols) % cols, (long long)cols);
        const long long period = shift == 0 ? 1 : cols / g;
        const double laneGap = gap * double(period);
        constexpr size_t kMaxAdded = 5000000;  // notes added by one click: memory, not the count
        size_t added = 0;
        bool cut = false;
        for (long long r = 1; r <= period && double(r) <= total && !cut; ++r) {  // the lane of notes r, r + period, ...
            EdNote n = first;
            n.sel = false;
            n.len = 0;
            n.col = uint16_t(((first.col + r * shift) % cols + cols) % cols);
            const double count = std::floor((total - double(r)) / double(period)) + 1;  // notes in this lane
            double j = 0;  // the lane's notes placed so far
            while (j < count) {
                const double t = first.t + gap * double(r) + laneGap * j;
                // This note and those after it within 1 ms of it.
                double inMs = laneGap > 0 ? std::floor((1.0 - 1e-9) / laneGap) + 1 : count;
                inMs = std::min(inMs, count - j);
                n.t = t;
                setStack(n, Count::fromDouble(inMs));  // one stack, of any size, for the millisecond's notes
                notes_.push_back(n);
                if (++added >= kMaxAdded) cut = true;
                if (cut) break;
                j += inMs;
            }
        }
        sortNotes();
        dirty_ = statsDirty_ = true;
        if (cut) flash("EZ Spam: stopped at 5,000,000 notes of the editor (stacks of notes) for one click");
    }

    void drawEventHelp(const std::string& name, float& y) {
        std::string help;
        for (const EventInfo& e : kEvents)
            if (name == e.name) help = e.help;
        if (help.empty())
            if (auto it = eventHelp_.find(name); it != eventHelp_.end()) help = it->second;
        if (help.empty()) help = "A custom event: its script decides what the values do.";
        // Word wrap to the panel.
        const float maxW = gfx::W - kPanelX - 24;
        std::string lineText, word;
        auto flushLine = [&]() {
            gfx::text(FontId::Ui, lineText, kPanelX, y, 16, kDim);
            y += 20;
            lineText.clear();
        };
        for (size_t i = 0; i <= help.size(); ++i) {
            const char c = i < help.size() ? help[i] : ' ';
            if (c == ' ' || c == '\n') {
                const std::string cand = lineText.empty() ? word : lineText + " " + word;
                if (gfx::measure(FontId::Ui, cand, 16).x > maxW && !lineText.empty()) {
                    flushLine();
                    lineText = word;
                } else {
                    lineText = cand;
                }
                word.clear();
                if (c == '\n') flushLine();
            } else {
                word += c;
            }
        }
        if (!lineText.empty()) flushLine();
        y += 8;
    }

    // ------------------------------------------------------------- state --
    std::string songId_, diff_, error_, title_, player_, opponent_, gf_, stage_, flash_;
    edtools::Extras songExtras_;  // the song's other keys, as JSON text (the Data tab edits them)
    const SongEntry* entry_ = nullptr;
    std::future<Prepared> job_;
    bool loaded_ = false, playing_ = false, dirty_ = false, dragging_ = false, typing_ = false;
    double dragT_ = 0;  // the note being stretched into a hold
    int dragCol_ = 0;
    bool needsVoices_ = true, eventsSeparate_ = true, boxing_ = false;
    bool hitPlayer_ = true, hitOpponent_ = true, metronome_ = false;
    double hitVolPlayer_ = 0.6, hitVolOpponent_ = 0.6, schedUpTo_ = 0;  // hitsound volumes; scheduled up to (ms)
    double rangeFrom_ = 0, rangeTo_ = 0;  // Section tab: a range of sections to copy
    bool audioOnly_ = false, reloadArmed_ = false;
    // The preview window (issue #36): what it shows (PreviewMode), its
    // downscroll, where it is (title bar included); 1 moving it, 2 resizing.
    int previewMode_ = 1, previewDrag_ = 0;
    bool previewDown_ = false;
    Rectangle previewRect_{12, 478, 228, 230};
    Vector2 previewGrab_{};
    // Full visuals: the game itself playing the chart as it is in the editor.
    std::unique_ptr<PlayState> full_;
    RenderTexture2D fullRt_{};
    bool fullDrawn_ = false, fullDown_ = false, reloadFull_ = false;
    unsigned editGen_ = 0, fullGen_ = 0;  // chart changes made / shown in the preview
    double editAt_ = -10, fullMs_ = 0, buildMs_ = 0;
    std::string fullError_;
    int saveFormat_ = kSaveJson;
    fs::path authoredPath_;
    std::string authoredHash_;
    bool onceStacks_ = false;  // buildJson writes each stack's note once (for a count chart)
    bool autoCharted_ = false;  // made by AutoChart: saved as .ghac only
    CountTable bigStacks_;      // stacks past 4,294,967,295 notes (EdNote::big)
    std::vector<std::string> bigLabels_;  // their "x..." labels, made when first drawn
    // The chart came with compressed spam (issue #51: iutk's .bin, .raid or a
    // count file of God's Hand before 2.5.0): saved as iutk .bin, never as
    // God's Hand's formats or JSON, which list notes.
    bool compressedSpam_ = false;
    int holdDir_ = 0;        // a touchscreen's UP / DOWN held: the way it goes on
    double holdNext_ = 0;    // and when the next step comes
    Count stackOf(const EdNote& n) const {
        if (n.stack) return Count(n.stack);
        return n.big < bigStacks_.size() ? bigStacks_[n.big] : Count(1);
    }
    // The stack with no copy of a big one (a max-notes chart's are 8 KB each):
    // the table's own, or `small` filled in.
    const Count& stackRef(const EdNote& n, Count& small) const {
        if (!n.stack && n.big < bigStacks_.size()) return bigStacks_[n.big];
        small = Count(n.stack ? n.stack : 1);
        return small;
    }
    void addStackTo(const EdNote& n, Count& sum) const {  // sum += the stack
        if (n.stack) sum += Count(n.stack);
        else if (n.big < bigStacks_.size()) sum += bigStacks_[n.big];
        else sum += Count(1);
    }
    // "x..." over a stacked note, short ("4.2e9", "5.0e19725" past six
    // digits): a big stack's worked out once, not every frame.
    // s cut into lines no wider than `width` at `size` (between characters:
    // a count's digits have no spaces to break at).
    static std::vector<std::string> splitToWidth(const std::string& s, float width, float size) {
        std::vector<std::string> out;
        size_t i = 0;
        while (i < s.size()) {
            size_t lo = 1, hi = s.size() - i;  // the longest prefix that fits (at least one character)
            while (lo < hi) {
                const size_t mid = (lo + hi + 1) / 2;
                if (gfx::measure(FontId::Ui, s.substr(i, mid), size).x <= width) lo = mid;
                else hi = mid - 1;
            }
            out.push_back(s.substr(i, lo));
            i += lo;
        }
        return out;
    }
    static std::string shortCount(const Count& c) {
        std::string s = c.shown(6, 0);
        if (const size_t e = s.find('e'); e != std::string::npos && e > 3) s.erase(3, e - 3);
        return s;
    }
    std::string stackLabel(const EdNote& n) {
        if (n.stack) return shortCount(Count(n.stack));
        if (n.big >= bigStacks_.size()) return "1";
        if (bigLabels_.size() < bigStacks_.size()) bigLabels_.resize(bigStacks_.size());
        std::string& l = bigLabels_[n.big];
        if (l.empty()) l = shortCount(bigStacks_[n.big]);
        return l;
    }
    void setStack(EdNote& n, const Count& c) {
        if (c.isZero() || (c.fits64() && c.w[0] <= kMaxStack)) {
            n.stack = c.isZero() ? 1u : uint32_t(c.w[0]);
            n.big = 0;
        } else {
            n.stack = 0;
            n.big = bigStacks_.intern(c);
        }
    }
    int flpMode_ = 0;                     // several FL Studio files at once: 0 Auto, 1 overlaid, 2 one after another
    bool flpPicking_ = false;             // a phone's file manager is choosing them
    std::vector<std::string> pendingFlp_;  // chosen, to import on the next update
    int keys_ = 4, snapIdx_ = 3, typeIdx_ = 0, tab_ = 2, eventIdx_ = 0, fillPattern_ = 1, fillSide_ = 1, fillLane_ = 0;
    // EZ Spam (JS Engine's Note Spamming tab)
    bool ezMode_ = false;
    double ezCount_ = 1, ezMult_ = 1, ezScroll_ = 0, ezStretch_ = 1, ezShift_ = 1, ezDupes_ = 1;
    long selEvent_ = -1;
    double cur_ = 0, lastT_ = 0, speed_ = 1, flashAt_ = -10, escAt_ = -10;
    double playRate_ = 1, instVol_ = 1, voiceVol_ = 1, copyBack_ = 1;
    Count stackAmount_{10};  // Spam tools: notes a stack gets (any number)
    float zoom_ = 1.0f;
    float colScroll_ = 0;    // the first lane shown, on charts wider than the screen
    bool laneDrag_ = false;  // the lane bar is being dragged
    Vector2 boxA_{};
    Ui ui_;
    std::vector<EdNote> notes_, clipboard_;
    bool clipWhole_ = false;  // the clipboard holds whole sections
    std::vector<psych::ChartEvent> clipEvents_;
    std::vector<EdSection> sections_;
    std::vector<double> starts_, beatStarts_;
    std::vector<psych::ChartEvent> events_;
    std::vector<std::string> noteTypes_, eventNames_;
    std::map<std::string, std::string> eventHelp_;
    std::string eventV1_, eventV2_, eventsFile_, eventsHash_;
    bool ambiguousEvents_ = false;
    std::vector<UndoStep> undo_, redo_;
    struct VisNote {  // a note on screen this frame
        double t = 0;  // its time
        float cx = 0, y = 0;
        int dir = 0;
        bool mine = false, typed = false, sel = false;
        uint16_t type = 0;
        uint32_t stack = 1;
        std::string count;  // a stack's notes, as its label shows them
    };
    std::vector<VisNote> vis_;
    std::vector<double> rowOfCol_;  // drawing notes: each column's last row of the chart drawn
    // Where a label fits (each column's notes in time order): in each `room`
    // px of the chart (`pp` px a ms) a column's first note, unless the first
    // of the rows before is nearer than `room` on screen - the chart's rows,
    // not the screen's, so the labels chosen hold still as it scrolls, and
    // none closer than `room` (each is that far from the row before's first,
    // shown or not, and that one is at least as far down as any shown).
    struct LabelRoom {
        double perMs;
        float room;
        std::vector<double> row;
        std::vector<float> y;
        LabelRoom(double pp, float room) : perMs(pp / room), room(room), row(size_t(2 * kMaxKeys), -1e300), y(size_t(2 * kMaxKeys), -1e9f) {}
        bool fits(int col, double t, float at) {
            const double r = std::floor(t * perMs);
            if (r == row[size_t(col)]) return false;  // not its row's first
            row[size_t(col)] = r;
            const bool ok = at - y[size_t(col)] >= room;
            y[size_t(col)] = at;
            return ok;
        }
    };
    std::vector<std::string> typeNames_{""};  // EdNote::type -> name
    std::vector<char> typeHurt_{0};           // ... a mine (Hurt Note)
    Stats stats_;
    size_t statsSize_ = size_t(-1);
    bool statsDirty_ = true;
    bool exactPlace_ = false;  // Charting tab: notes only selected in their own cell
    // The panel (issue #86): each tab's scroll; 1 dragging its empty space, 2 its bar.
    float panelScroll_[8] = {};
    int panelDrag_ = 0;
    float panelGrab_ = 0;
    // Section tab: what copying, pasting and clearing take; Threadripper's tools.
    bool affectNotes_ = true, affectEvents_ = true, repeatSwap_ = false;
    int sideIdx_ = 2, repeatCam_ = 0;
    double jackAmount_ = 1, repeatNext_ = 1;
    // Spam tab: where the tools act (0 the section, 1 the range, 2 everything).
    int spamRange_ = 0;
    double laneShift_ = 1, unstackMs_ = 1;
    bool laneCap_ = false;
    // Echo tab (Threadripper's)
    edtools::EchoOptions echo_;
    int echoSource_ = 0;
    std::string echoInfo_;
    // The selected event's last edit (a run of them is one undo step).
    long lastEdited_ = -1;
    double lastEditAt_ = -10;
    // Charting tab: each track's volume and mute, and the editor's own settings.
    double voiceVolO_ = 1, metroVol_ = 0.5, metroOffset_ = 0, undoMax_ = 100;
    bool muteInst_ = false, muteVoiceP_ = false, muteVoiceO_ = false, freeScroll_ = false, noWarn_ = false;
    bool autosave_ = true;
    double autosaveMin_ = 2, autosaveMax_ = 10, autosaveAt_ = 0;
    int theme_ = 0, wave_ = 0;
    int grid_ = 0;          // 0 Psych's cells, 1 lines (issue #113)
    bool userSel_ = false;  // the selection was made on purpose (not just the note placed or the notes pasted)
    bool touchSelect_ = false;  // touchscreens: a tap selects notes instead of removing them
    unsigned view_ = 15;
    unsigned custom_[3] = {0x1C1628, 0x2C2242, 0x0E0A16};
    // The advanced editor (issue #87): its timeline (the time at its left
    // edge, pixels a millisecond, the tracks scrolled), the selected events
    // (indexes in events_, ascending), what the mouse drags, the loop.
    bool advanced_ = false, tlShown_ = false, advLoop_ = false, advSnap_ = true, tlMoved_ = false, fullBack_ = false;
    double tlStart_ = 0, tlPpm_ = 0.1, loopA_ = 0, loopB_ = 0, nudgeAt_ = -10;
    float tlRowScroll_ = 0, advSplit_ = 486, inspScroll_ = 0, inspGrab_ = 0;
    int inspDrag_ = 0;
    std::vector<long> advSel_;
    // 0 none, 1 clips moved, 2 a clip's end, 3 the line, 4 a box, 5 the bar above the timeline, 6 a camera cross
    int tlDrag_ = 0;
    double tlGrabMs_ = 0, tlDeltaMs_ = 0, tlPrimaryT_ = 0, tlSelMin_ = 0, tlStretchEnd_ = 0, tlClickAt_ = -10;
    float tlGrabX_ = 0;
    long tlStretch_ = -1, crossEv_ = -1;
    float crossCam_[3] = {0, 0, 1};  // the camera a dragged cross was grabbed with (scroll x, y, zoom)
    Vector2 tlBox_{}, tlClickPos_{};
    std::string advNewName_;
    std::vector<psych::ChartEvent> evClip_;  // events copied (Ctrl+C), from the first one's time
    // What the timeline knows of the events (tlCache): tracks, each event's track and end.
    unsigned tlGen_ = ~0u;
    size_t tlCount_ = size_t(-1);
    std::vector<std::string> tlNames_;
    std::vector<Color> tlColours_;
    std::vector<uint8_t> tlHasLen_;  // the track's events have a length (to drag)
    std::vector<size_t> tlCounts_;
    std::vector<uint16_t> tlRow_;
    std::vector<double> tlEnd_;
    double tlLongest_ = 0;
    // Issue #102: the length field of each custom event name (none: it
    // happens at once), and the song's scripts as clips above the events
    // (scriptSel_ the selected one; drags 7 a script moved, 8 its start, 9
    // its end, from scriptDragA_ / B_ where it was grabbed).
    std::map<std::string, std::optional<edtools::EventField>> lenCache_;
    std::vector<ScriptClip> scriptClips_;
    long scriptSel_ = -1;
    int scriptDragIdx_ = -1;
    double scriptDragA_ = 0, scriptDragB_ = 0;
    // What the system's file picker is choosing: FL Studio files, a chart, events.
    enum PickKind { kPickFlp = 0, kPickChart = 1, kPickEvents = 2 };
    int pickKind_ = kPickFlp;
    bool help_ = false;                       // F1
    std::string armedWhat_;                   // an action asked about (unsaved changes), and when
    double armedAt_ = -10;
    std::vector<std::string> autosaveFiles_;  // the list File > Open autosave shows
    // Waveforms (one a track) and the notes-a-second graph.
    std::array<Wave, 3> waves_;
    std::array<std::future<Wave>, 3> waveJobs_;
    std::array<const Pcm*, 3> waveOf_{};
    edtools::NpsGraph nps_;
    unsigned npsGen_ = ~0u;
    size_t npsCount_ = size_t(-1);
    double npsAt_ = -10, npsEnd_ = 1000;
    Buddy buddies_[2];  // Lil' Buddies: the opponent, the player
    PcmPtr inst_, voiceP_, voiceO_;
};

std::unique_ptr<State> makeChartEditor(const std::string& songId, const std::string& diff) {
#ifdef GH_ENABLE_GHX
    if(const auto* song=app().library.find(songId))
        for(size_t i=0;i<song->diffs.size()&&i<song->chartPaths.size();++i)
            if(song->diffs[i]==diff&&hasGhxExtension(song->chartPaths[i]))
                return makeGhxEditor(song->chartPaths[i],*song);
#endif
    return std::make_unique<ChartEditorState>(songId, diff);
}

}  // namespace gh
