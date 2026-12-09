// God's Hand of Principality and Demise. Copyright (c) 2026 deatuamae67-crypto.
// All rights reserved; see LICENSE. Forking is not allowed: contribute through issues.

// The duel. Built-in songs use the game's own stages and figures; mod songs
// that ship Psych Engine content (characters, stages, Lua scripts) run in
// "Psych mode": a Flixel-style scene driven by the scripts, with the same
// judgement, input and HUD underneath.
#pragma once

#include <algorithm>
#include <deque>
#include <future>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "note_renderer.hpp"
#ifdef GH_ENABLE_GHX
#include "ghx_paged_session.hpp"
#include "ghx_script_window.hpp"
#endif
#include "note_splash.hpp"
#include "app.hpp"
#include "characters.hpp"
#include "gfx.hpp"
#include "keys.hpp"
#include "lua_host.hpp"
#include "raylib.h"
#include "replay.hpp"
#include "scene.hpp"
#include "scene_draw.hpp"
#include "video.hpp"
#include "visualizer.hpp"
#include "stage.hpp"

namespace gh {

class PlayState : public State, public ScriptGame {
public:
    explicit PlayState(PlayRequest r);
    ~PlayState() override;
    bool wantsMenuMusic() const override { return false; }
    std::string perfInfo() const override;
    TouchLayout touchLayout() const override;
    bool keepsPictures() const override { return true; }
    bool motionBlurred() const override { return true; }
    // Resume, Restart, Options, [Remove / Keep Note Multipliers,] Exit to menu
    // (the multipliers' item only for a chart that has them, issue #58).
    std::vector<std::string> pauseItems(bool psychNames) const;
    bool noMultipliers() const;  // WR mode, or Note multipliers OFF (issues #58 and #68)
    void openChartEditor();
    void openOptions();
    // The chart editor's preview (PlayRequest::preview): the song's position,
    // set before each update; ready once loaded; what failed, if it did.
    void setPreviewTime(double ms) { previewMs_ = ms; }
    bool previewReady() const { return phase_ == Phase::Playing || phase_ == Phase::Ending; }
    bool previewFailed() const { return phase_ == Phase::Error; }
    const std::string& previewError() const { return error_; }
    // The game camera (Psych's camGame) for the advanced event editor (issue
    // #87): its scroll and zoom; false for a song without a Psych stage.
    bool previewCamera(float& scrollX, float& scrollY, float& zoom) const {
        if (!psych_ || !scene_ || !previewReady()) return false;
        scrollX = scene_->camGame.scrollX;
        scrollY = scene_->camGame.scrollY;
        zoom = scene_->camGame.zoom;
        return true;
    }
    // Keys bound to a lane are notes, not volume keys.
    bool keyReserved(int key) const override {
        return key > 0 && key < int(keyLane_.size()) && keyLane_[size_t(key)] >= 0;
    }
    void onResume() override;
    void enter() override;
    void update(double dt) override;
    void draw() override;

    // ---- ScriptGame (play_psych.cpp)
    double songPosition() const override { return songMs_; }
    bool getGameProp(std::string_view path, scene::Value& out) override;
    bool setGameProp(std::string_view path, const scene::Value& v) override;
    void recalculateRating() override;
    void triggerEvent(const std::string& name, const std::string& v1, const std::string& v2) override;
    void debugPrint(const std::string& text, uint32_t argb) override;
    void debugNotice(const std::string& text, bool error, bool debugMode) override;
    void endSong() override;
    void restartSong() override;
    void exitSong() override;
    void startCountdown() override;
    void startAndEnd() override;
    bool keyState(std::string_view action, int mode) override;
    bool keyboardState(std::string_view key, int mode) override;
    bool mouseState(std::string_view button, int mode) override;
    float mouseX() override;
    float mouseY() override;
    void playSound(const std::string& file, double volume, const std::string& tag, bool loop) override;
    void soundCommand(const std::string& tag, std::string_view cmd, double a, double b, double c) override;
    double soundQuery(const std::string& tag, std::string_view what) override;
    int noteCount(std::string_view group) override;
    std::vector<std::string> singAnimations() override;
    bool noteGet(std::string_view group, int index, std::string_view field, scene::Value& out) override;
    bool noteSet(std::string_view group, int index, std::string_view field, const scene::Value& v) override;
    void changeCharacter(int who, const std::string& name) override;
    void healthBarColors(uint32_t left, uint32_t right) override;
    void timeBarColors(uint32_t left, uint32_t right) override;
    bool startVideo(const std::string& name, bool canSkip) override;
    std::string saveDir() override;
    void precacheCharacter(const std::string& name, int who) override;
    void openCustomSubstate(const std::string& name, bool pauseGame) override;
    void closeCustomSubstate() override;
    void insertToCustomSubstate(const std::string& tag) override;
    bool loadSong(const std::string& name, int difficulty) override;
    bool makeVideoSprite(const std::string& tag, const std::string& name, float x, float y, const std::string& cam,
                         bool loop) override;

private:
    enum class Phase { Loading, Waiting, Playing, Paused, Dead, Ending, Error };

    // ---- flow (state_play.cpp)
    void setup();
    void restart();
    void beginCountdown();
    void handleInput();
    void handleNoteEvents();
    void processChartEvents();
    void onBeat(int64_t b);
    void onStep(int64_t s);
    void onSection(int64_t s);
    void pause();
    void resume();
    void updatePause();
#ifdef GH_ENABLE_GHX
    void seekPagedPractice(double deltaMs);
#endif
    void updateDead();
    void die();
    void exitToMenu();
    void finish();
    void popup(const std::string& text, Color c, const std::string& timing);
    void splash(int side, int lane);
    CharacterState& charOf(int side) { return (side == 1) == playerLeft_ ? left_ : right_; }

    // ---- layout and drawing (state_play.cpp)
    float noteSize() const;
    float laneWidth(int keys = 0) const;  // 0: the chart's
    void layoutStrums();
    Vector2 strumCenter(int side, int lane) const;
    scene::Strum& strum(int side, int lane);
    const scene::Strum& strum(int side, int lane) const;
    void drawMine(Vector2 c, float size, float alpha, float rot);
    void drawLanes();
    void adaptNoteGap();  // Note detail "Adaptive": see noteGap_
    void drawDebugOverlay();  // F3: chart, clock, audio, notes, frame times (S2X's debug menu)
    void drawHud();
    void drawUnderNotes();  // rating popups and countdown (under the notes, as Psych's comboGroup)
    void drawHudLayer();  // lanes, effects and HUD with the HUD camera
    void drawHudCentered(bool underNotes = false);
    void setGameWidth(float w);  // FlxG.width
    void drawPause();
    void drawPsychPause();  // the Psych Engine interface's pause menu
    void drawForgePause();  // PulseForge's (Menu style: PulseForge)
    void stopPauseMusic();
    void drawDead();
    void drawLoading();
    void drawDebugLog();
    void drawWatermark();
    void drawShameWatermark();  // AutoChart charts: "AUTOCHARTED", mid-screen
    void syncScriptBpm();
    void updateVisualizer(double dt);
    void drawVisualizer() const;
    Rectangle visualizerArea() const;
    bool hudShown(const char* name, float* alpha = nullptr) const;
    // Psych's HUD objects (healthBar, iconP1, iconP2, scoreTxt, timeBar,
    // timeTxt, botplayTxt): they start where Psych 0.7.3 puts them, scripts
    // read and change them, and the HUD is drawn where they are. The engine
    // does to them what Psych's PlayState does each frame (icons' bop and
    // place, the score's zoom, the time text, BOTPLAY's blink, the time bar's
    // fade-in) before onUpdatePost.
    struct PsychHudLayout {
        Rectangle bar{};  // healthBar.png's place
        float inset = 3, scoreY = 0, timeTxtY = 0, timeBarY = 0, botY = 0;
        Vector2 timeBarSize{400, 19};
    };
    PsychHudLayout psychHudLayout() const;
    void initHudObjects();
    void updateHudObjects(double dt);
    // JS Engine's Icon Bounce (issue #65): what a beat does to the icons, and
    // what each frame does after it (the HUD objects in Psych songs).
    void bopIcons(int64_t beat);
    void updateIconBounce(double dt);
    std::string psychScoreLine() const;
    void updateScoreText(bool miss);  // Psych's updateScore: preUpdateScore, the text, onUpdateScore
    void refreshScoreLine();          // the values changed by a script, without the callbacks
    scene::Sprite* hudObject(const char* name) const;  // nullptr outside Psych songs
    Vector2 hudMoved(const char* name) const;           // how far scripts moved it from Psych's place
    double scrollSpeed() const;

    // ---- Psych mode (play_psych.cpp)
    bool setupPsych();
    scene::CharacterPtr makeCharacter(const std::string& name, bool isPlayer, int slot);
    void placeCharacter(scene::Character& c, int slot);
    void loadScripts(bool afterHud);
    // The song's scripts that run for part of it (the chart's ghScriptTimes,
    // set on the advanced editor's timeline: issue #102), loaded when the
    // song reaches their start (onCreate, onCreatePost, the events pushed)
    // and stopped at their end.
    struct ScriptSpan {
        std::string path;
        double startMs = 0, endMs = -1;
        bool started = false, stopped = false;
    };
    std::vector<ScriptSpan> scriptSpans_;
    bool spansSeen_ = false;
    void updateScriptSpans();
    void setScriptGlobals();
    void updateStatGlobals();
    void psychUpdate(double dt);
    void psychDraw();
    void psychNoteHit(const GameEvent& ev, bool opponent);
    // JS Engine's health drain (issues #59 and #65), from Freeplay's
    // modifiers or the opponent's character: into cfg_ and the session.
    void updateDrain();
    void psychMiss(const GameEvent& ev, bool ghost);
    void psychBeat(int64_t b);
    void psychFocus(int side);
    void focusWho(int who);            // camera on 0 bf, 1 dad, 2 gf (Psych moveCamera)
    void moveCameraSection(int64_t sec);   // Psych moveCameraSection
    void psychHoldRefresh();
    // JS Engine's ghosts (issue #74). doubleGhostHit: a note of a chord makes
    // the singer take the chord's first pose and its ghost sing this one
    // (true: it set the singer's pose). crossFadeHit: Cross Fade sections and
    // notes leave faded copies of their singers.
    bool doubleGhostHit(const GameEvent& ev, int side, scene::Character& ch, const std::string& anim);
    void crossFadeHit(uint16_t noteType, uint8_t flags, bool opponent);
    int ghostChecks_[2] = {};               // chords looked for this frame, a side (JS Engine: 4 at most)
    std::vector<uint8_t> crossFadeSections_;  // the chart's sections with crossFade on (JS Engine 2026)
    int crossFadeTypes_[2] = {-1, -1};        // the "Cross Fade" and "GF Cross Fade" note types (-1: none)
    void handleBuiltinEvent(const psych::ChartEvent& e);
    bool handleSliceEvent(const psych::ChartEvent& e);  // V-Slice and P-Slice camera and scroll events
    void moveCameraFollow(float x, float y, const std::string& ease, double seconds);
    scene::Character* charForSide(int side);
    std::string singAnim(int side, int lane, uint8_t flags) const;
    void loadIcons();
    void updateSounds(double dt);
    void releaseAudio();
    bool shadersEnabled() override;
    std::string modsDir() override;
    void loopSong(double ms) override;
    bool gamepadState(int pad, std::string_view button, int mode) override;
    double gamepadAxis(int pad, int axis) override;
    bool makeExtraCharacter(const std::string& tag, const std::string& name, bool isPlayer, float x, float y) override;
    bool playVideoOnTop(const std::string& tag, const std::string& name, bool loop) override;
    double systemStat(std::string_view what) override;
    void doTwist() override;
    void discordPresence(const std::string& details, const std::string& state) override {
        scriptDetails_ = details;
        scriptState_ = state;
    }
    std::string cpuTempSource() override;
    // JS Engine events: camera twist, fake length, popups, credits, bot energy...
    bool handleJsEngineEvent(const psych::ChartEvent& e);
    bool handleDekEvent(const psych::ChartEvent& e);
    void updateJsEngine(double dt);
    void drawNotices();
    void drawBotEnergy();
    // The song's length: its audio's (Psych's FlxG.sound.music.length), or
    // the end of the last note when it has no audio.
    void presence(discord::Activity& a) const override;
    std::string scriptDetails_, scriptState_;  // a script's own Discord status lines
    mutable int64_t presenceEnd_ = 0;  // Discord's "left": kept still while the song runs on time
    double songEndMs() const {  // the audio's end, on the chart's clock (Psych 1.0's offset)
        return audioLenMs_ > 0 ? audioLenMs_ + chart_.songOffsetMs : chart_.lengthMs;
    }
    double shownLengthMs() const { return fakeLenMs_ >= 0 ? fakeLenMs_ : songEndMs(); }
    void startPreview();
    double previewMs_ = 0;  // the editor's clock (the preview's song position)
    // The song's mixer. The editor's preview has one of its own that is never
    // heard, so what its scripts do to the music (volume, pause, seek) leaves
    // the editor's audio alone.
    Mixer& mixer() { return quietMixer_ ? *quietMixer_ : app().mixer; }
    std::unique_ptr<Mixer> quietMixer_;
    struct NoteRef { uint8_t side; uint16_t lane; uint32_t idx; };
    LaneNote* noteRef(std::string_view group, int index, int* sideOut = nullptr, int* laneOut = nullptr);

    struct Popup {
        std::string text, timing;
        Color c;
        double t0;
        Count combo;
        int rating = -1;     // 0 sick .. 3 shit (the Psych interface's pictures)
        uint32_t seed = 0;   // Psych's random fall for this one (popUpScore's velocities)
        float beat = 0.5f;   // a beat (s) when it popped: Psych fades the rating a beat later
    };
    struct DebugLine {
        std::string text;
        Color c;
        double t;
    };
    // Tagged script sounds stream (they can seek, report time and change pitch).
    struct ScriptSound {
        Music mus{};
        std::shared_ptr<std::vector<unsigned char>> bytes;  // the stream reads from here
        double volume = 1, fadeFrom = 0, fadeTo = 0, fadeDur = 0, fadeT = 0, pitch = 1;
        bool loop = false, fading = false, paused = false, started = false, finishedSent = false;
    };
    struct Substate {
        std::string name;
        bool active = false, pausesGame = false;
        std::vector<std::string> members;  // objects inserted into it
    };
    Substate substate_;
    Color timeBarFill_{0, 0, 0, 0}, timeBarBack_{0, 0, 0, 0};
    struct NoteVis {
        float alpha = 1, offsetX = 0, offsetY = 0, multSpeed = 1;
        bool visible = true;
    };

    PlayRequest req_;
    const SongEntry* entry_ = nullptr;
    Phase phase_ = Phase::Loading;
    std::future<Prepared> job_;
    Prepared prep_;
    std::string error_;
    Chart chart_;
    Session session_;
    std::vector<GameEvent> noteEventScratch_;
#ifdef GH_ENABLE_GHX
    std::unique_ptr<GhxPagedSession> paged_;
    double pagedClock_=0;
    bool pagedScriptDirty_=true, pagedScriptWarned_=false;
    bool pagedScriptQueryLogged_=false, pagedScriptNonemptyLogged_=false;
    std::vector<GhxScriptNoteRef> pagedScriptRefs_;
    void refreshPagedScriptWindow();
    bool pagingCall(double eventMs,int lane=-1,int input=0);
#endif
    bool pagedMode() const {
#ifdef GH_ENABLE_GHX
        return bool(paged_);
#else
        return false;
#endif
    }
    SessionConfig cfg_;
    Stage stage_;
    CharacterState left_, right_;
    Color leftColor_{}, rightColor_{};
    AudioVisualizer vis_;  // issue #24: the bars in the top-right corner
    bool playerLeft_ = false;
    double songMs_ = -1e9, leadMs_ = 0, rate_ = 1.0, speedMult_ = 1.0;
    float gameW_ = gfx::W;  // Flixel's FlxG.width (scripts may narrow the picture)
    std::map<std::string, scene::Value, std::less<>> classVars_;  // openfl/lime window values and friends
    int64_t lastBeat_ = -100000, lastStep_ = -100000, lastSection_ = -100000;
    int lastFocus_ = -1;
    int64_t lastCount_ = -100000;  // the countdown's beat (to countdownToMs())
    // The chart time the countdown counts to: the music's start (Psych 1.0's
    // song offset away), or the chart's own when its music starts after it
    // (a positive offset): the notes before the music can be played too.
    double countdownToMs() const { return std::min(chart_.songOffsetMs, 0.0); }
    bool closeAfterVideo_ = false;  // JS Engine's event7 "Play Video": the game closes after it
    bool titleSet_ = false;         // the window has the song's name (windowName, a script)
    bool deadLoop_ = false;         // the game over's loop started
    bool songKey7();
    void setWindowTitle(const std::string& title);
    std::string gameOverName(std::string_view var) const;
    double scriptBpm_ = 0;  // the tempo the scripts were last told (curBpm)
    bool sessionFresh_ = false;  // made in setup, before the scripts: restart() keeps it
    bool creating_ = false;      // the scripts' onCreate/onCreatePost: every note is still to come
    std::vector<bool> gfSection_;  // sections whose notes GF mostly sings (the camera goes to her)
    void findGfSections();
    float camZoom_ = 1, hudZoom_ = 1, beatPulse_ = 0, minePulse_ = 0, healthShown_ = 1;
    Vector2 camFocus_{640, 370};
    // The receptors' hit animation, as Psych's StrumNote (issue #36): it starts
    // over at every hit (confirmAt_) and goes back to static at confirmUntil_
    // - 1.25 steps after the opponent's and the bot's hits, so it follows the
    // BPM - or, after the player's own press, when the key is let go.
    double confirmAt_[2][kMaxKeys] = {}, confirmUntil_[2][kMaxKeys] = {};
    bool confirmHeld_[kMaxKeys] = {};  // the key held now hit a note
    // The colour Options > Note color preset gave the note that last lit each
    // receptor (issue #50): the receptor and its splash light up in it, as
    // Psych's take the note's colours. 0xFF000000 (notecolor::kOwn): the
    // direction's own.
    uint32_t confirmColor_[2][kMaxKeys] = {};
    void strumConfirm(int side, int lane);
    void strumKeepLit(int side, int lane);
    void strumHit(int side, int lane, double noteMs, uint8_t flags);  // a note hit: lit in its colour
    // The preset's colour for a note of this song (notecolor::of; flags: the
    // note's, kFlagGF for Girlfriend's), kOwn with Normal.
    uint32_t presetColor(int side, int lane, double noteMs, uint8_t flags = 0) const;
    float confirmGlow(int side, int lane, double* since = nullptr) const;  // 0: not lit
    int heldCount_[kMaxKeys] = {};
    std::vector<int> keyLane_ = std::vector<int>(Input::kMaxCodes, -1);
    std::vector<Popup> popups_;
    // Notes per second for the note counter (JS Engine / H-Slice): hits in the last second.
    struct NpsMark {
        double t;
        Count player, opponent;  // hits so far
    };
    std::deque<NpsMark> npsWindow_;
    Count nps_, maxNps_, npsOpp_, maxNpsOpp_;  // yours, the opponent's
    Count maxNpsBoth_;                         // both sides together at most (HaxePixel's showcase)
    // Options: Showcase mode (issue #69) for this song - the preset
    // (kShowcase...) and its green screen.
    int showcase_ = 0;
    bool greenScreen_ = false;
    static constexpr Color kShowcaseGreen{0, 128, 0, 255};  // FlxColor.GREEN
    bool showcaseHides(const char* name) const;  // a HUD object the preset hides
    std::string showcaseBotText() const;         // JS (V1): the hits and notes per second where BOTPLAY goes
    void drawShowcase();                         // the preset's own counts, over the HUD
    void drawShowcaseSides();                    // JS (V2): each side's under its receptors, both in the middle
    void drawShowcaseBoxes();                    // HaxePixel's Version: the boxes along the top
    bool showcaseNm(int side) const;             // a side's note multiplier's "NM:" count is shown (issue #89)
    static std::string totalMultiplierText(const std::string& left, const std::string& right, const char* sep);
    float boxW_[5] = {};                         // HaxePixel's boxes: the widest each has been this song
    bool visYield_ = false;                      // HaxePixel's row took the visualizer's place this frame
    void showcaseText(const std::string& t, float x, float y, float size, Color c, int align, float border) const;
    // Spam charts (S2X's adaptive note budget): notes of a lane closer than
    // noteGap_ pixels are drawn once. 1 = every pixel; doubled while the frame
    // rate stays under its target with thousands of notes on screen, halved
    // again once the screen holds clearly fewer than when it had to grow.
    float noteGap_ = 1.0f;
    NoteRenderer noteRaster_;  // Options > Note renderer
    bool debugOverlay_ = false;
    bool rendering_ = false;  // the rendering mode records this song (App::renderer)
    bool uiFromMod_ = false;  // the Psych interface took pieces from this song's mod
    void stopRendering();
    int drawnNotes_ = 0, candidateNotes_ = 0;  // last frame: notes drawn / that 1 px would draw
    double drawnSum_ = 0, candidateSum_ = 0, gapTime_ = 0;
    int gapFrames_ = 0;
    double gapTooMuch_[6] = {};  // notes on screen with which gap 2^k was too slow
    gfx::Particles fx_;
    int pauseSel_ = 0, deadSel_ = 0;
    bool chartHasMultipliers_ = false;  // Change Note Multiplier events or compressed spam
    bool chartNmEvents_ = false;        // Change Note Multiplier events
    float pauseScroll_ = 0;  // the Psych pause menu's items glide to the selection
    double pausedAt_ = 0;
    Music pauseMusic_{};     // Psych's breakfast, fading in while paused
    // The scene as it stood when the game paused: shown under the pause menu
    // instead of drawing the whole scene again every frame (nothing moves).
    Texture2D pauseShot_{};
    void freePauseShot();
    float pauseMusicVol_ = 0;
    double loadStartReal_ = 0;  // nowSec() when loading started (--perf)
    double deadAt_ = 0, loadStart_ = 0, lastHitsound_ = 0, lastMissSfx_ = 0, waitStart_ = 0, endWaitStart_ = 0;
    // The keys the scripts look at while they hold the countdown (a character
    // selector's LEFT, RIGHT, SPACE...): the countdown waits for them, and on
    // touchscreens each gets a button.
    std::vector<int> scriptKeys_;
    double lastSplash_[kMaxKeys] = {};

    // ---- Psych's note splashes (play_splash.cpp, issue #76)
    // What scripts gave the notes of a note type on a side (Psych's Note
    // fields, set on any of its notes): their picture and colours (#79) and
    // their splash. Unset colours are -1.
    struct TypeLook {
        std::string texture;  // the notes' picture in images/ ("" = the note skin)
        int8_t rgbOn = -1;    // rgbShader.enabled (-1 unset)
        int32_t rgb[3] = {-1, -1, -1};  // rgbShader.r/g/b, 0xRRGGBB
        float swap[3] = {0, 0, 0};      // colorSwap.hue/saturation/brightness (Psych 0.6.3)
        bool swapSet = false;
        std::string splashTex;          // noteSplashTexture / noteSplashData.texture
        bool splashOff = false;         // noteSplashDisabled / noteSplashData.disabled
        float splashSwap[3] = {0, 0, 0};  // noteSplashHue/Sat/Brt (Psych 0.6.3)
        bool splashSwapSet = false;
        int32_t splashRgb[3] = {-1, -1, -1};  // noteSplashData.r/g/b
        float splashA = -1;                   // noteSplashData.a
        int8_t splashRgbOn = -1;              // noteSplashData.useRGBShader
        bool splashGlobal = false;            // noteSplashData.useGlobalShader
    };
    std::map<uint32_t, TypeLook> typeLooks_;  // (side << 16) | note type
    TypeLook* typeLook(int side, int type, bool create);
    const TypeLook* typeLook(int side, int type) const;
    bool setTypeLook(int side, int type, std::string_view field, const scene::Value& v);
    bool getTypeLook(int side, int type, std::string_view field, scene::Value& out) const;
    // How the notes of a note type are drawn (issue #79): their own note skin
    // (a script's texture, Psych's HURTNOTE_assets, a JS Engine character's
    // noteskin, the chart's arrowSkin) and colours.
    struct NoteLook {
        int skin = -1;                  // PsychUi::extraSkin, -1: the note skin in use
        bool tmpl = false;              // that skin is a colour template
        bool own = false;               // drawn in its picture's own colours (rgbShader off, noteskins)
        int32_t rgb[3] = {-1, -1, -1};  // fixed parts of the note's colours (rgbShader.r/g/b)
        bool swap = false;              // Psych 0.6.3's colour swap
        float hsb[3] = {0, 0, 0};
    };
    std::vector<NoteLook> noteLooks_;
    std::vector<int16_t> noteLookOf_[2];  // per side, by note type: index into noteLooks_ (-1: the usual look)
    int sideSkin_[2] = {-1, -1};          // a side's own skin (its character's noteskin, the chart's arrowSkin)
    bool sideOwn_[2] = {false, false};    // ... drawn in its own colours (a JS Engine noteskin)
    int sideLook_[2] = {-1, -1};          // ... its look (for note types without their own)
    std::string sideSkinKey_[2];
    uint32_t looksGen_ = 1, looksBuilt_ = 0, looksUiGen_ = 0, looksEpoch_ = 0;
    int noteRules_ = -1;  // SplashRules for note types' own looks (the note skin's), -1 without the Psych interface
    std::map<std::string, int, std::less<>> skinOfKey_;  // a texture key -> its PsychUi skin
    int skinForKey(std::string_view key);
    void refreshNoteLooks();
    const NoteLook* noteLookOf(int side, int type) const {
        if (noteLooks_.empty()) return nullptr;
        const std::vector<int16_t>& v = noteLookOf_[side & 1];
        const int i = size_t(type) < v.size() ? v[size_t(type)] : sideLook_[side & 1];
        return i >= 0 ? &noteLooks_[size_t(i)] : nullptr;
    }
    int strumSkin(int side, const scene::Strum& st) { return st.texture.empty() ? sideSkin_[side & 1] : skinForKey(st.texture); }
    // A splash atlas: its pictures and the animations Psych's rules find in it.
    struct SplashSheet {
        std::string key;                 // as Psych names it ("noteSplashes/noteSplashes-electric")
        std::vector<std::string> files;  // its textures
        std::vector<psych::AtlasFrame> frames;
        SplashSkin skin;
        float originX = 0, originY = 0;  // the sprite's origin: half its first frame
        bool tmpl = false;               // a colour template (images/noteSplashes/)
    };
    // A splash on screen: which animation, since when (song ms), how fast,
    // and its colours - the picture's own (mode 0), a template's three
    // (mode 1: p[0..8]) or Psych 0.6.3's colour swap (mode 2: p[0..2]).
    struct LiveSplash {
        int sheet = 0;
        uint16_t lane = 0;
        uint8_t side = 1, dir = 0, variant = 0, mode = 0;
        double start = 0;
        float x = 0, y = 0, k = 1;  // its receptor's centre and size when it came (Psych places it once)
        float fps = 24, alpha = 0.6f;
        float p[9] = {};
    };
    int splashRules_ = -1;  // a SplashRules, or -1: God's Hand's bursts
    bool splashReady_ = false;
    std::string splashDefault_, splashDefKey_;  // Psych's default splash, and with the skin chosen
    std::vector<SplashSheet> splashSheets_;
    std::map<std::string, int, std::less<>> splashSheetOf_;  // key -> sheet (-1: not found)
    std::vector<LiveSplash> splashes_;
    std::vector<uint32_t> splashOrder_;  // drawSplashes: the splashes by colour
    uint32_t splashSeed_ = 1;
    scene::Files splashFiles_;
    std::unique_ptr<scene::GraphicCache> splashGfx_;
    Shader splashPalette_{}, splashSwap_{};
    int splashLoc_[4] = {-1, -1, -1, -1};  // palette r, g, b; swap hsb
    bool splashShaders_ = false;
    void setupSplashes();
    void builtinTypeLooks();
    int splashSheet(const std::string& key);  // -1 when there is no such atlas
    // A Psych splash on a receptor for a note of `type` (`hitColour`: the
    // colour it was drawn in, notecolor::kOwn for its direction's); false
    // when God's Hand's bursts go instead.
    bool psychSplash(int side, int lane, int type, uint32_t hitColour);
    void drawSplashes();
    void unloadSplashShaders();
    bool finished_ = false, songStarted_ = false, countdownStarted_ = false, endRequested_ = false;
    double songStartAt_ = -1;  // when the song started (Psych's time bar fades in)
    double scoreBopAt_ = -10;  // last note you hit (Psych's score text zoom)
    std::map<std::string, Vector2, std::less<>> hudHome_;  // the HUD objects' places at the start
    float iconHomeX_[2] = {0, 0};     // where the engine put iconP2 (0) and iconP1 (1) this frame
    std::string scoreEngineText_, timeEngineText_, botEngineText_;  // what the engine wrote in them
    bool scoreDirty_ = false, scoreDirtyMiss_ = false, scoreBopping_ = false, timeFadeDone_ = false;
    bool scoreStale_ = false, inScoreUpdate_ = false;  // a script changed the values; in preUpdateScore/onUpdateScore
    bool scoreVetoed_ = false;  // preUpdateScore stopped the last update: no silent refresh until one goes through
    double botplaySine_ = 0;
    size_t eventIdx_ = 0;
    std::deque<DebugLine> debug_;
    std::unique_ptr<scene::Scene> scene_ = std::make_unique<scene::Scene>();

    // Psych mode
    bool psych_ = false;
    std::string stageName_ = "stage";
    bool baseStage_ = false;  // stage built from the original game's layout
    RenderTexture2D camRt_{};  // a camera with shaders is drawn here first
    struct VideoSlot {
        std::unique_ptr<VideoPlayer> player;
        std::string name, tag;
        bool loop = false, skippable = true, waiting = false, fit = false;  // fit: stretched over the screen
    };
    std::unique_ptr<VideoSlot> cutscene_;
    // The song's own background video (Background.mpg beside its audio or
    // chart): it plays in time with the song in place of the stage and the
    // characters (issue #36's "charts made in sniff").
    std::unique_ptr<VideoPlayer> bgVideo_;
    void openBackgroundVideo();
    void drawBackgroundVideo();
    std::map<std::string, VideoSlot> videoSprites_;
    bool openVideo(VideoSlot& v);
    bool updateVideos(double dt);  // true while a cutscene holds the game
    void drawCutscene();
    bool capturing_ = false;
    std::unique_ptr<ScriptHost> scripts_;
    SceneRenderer renderer_;
    std::vector<NoteRef> noteOrder_;  // every note in time order (script note ids)
    std::map<uint64_t, NoteVis> noteVis_;
    std::map<std::string, ScriptSound> sounds_;
    std::vector<Sound> oneShots_;
    Texture2D iconTex_[2] = {};
    int iconFrames_[2] = {0, 0};
    // The icons' scale and turn (0: iconP2, the left one; 1: iconP1) - in
    // Psych songs the HUD objects', copied in and out - and the tweens a beat
    // starts on them (FlxTween's: from, to, time, length, ease).
    struct IconTween {
        float from = 0, to = 0;
        double t = 0, dur = 0;
        const char* ease = "linear";
        bool on = false;
    };
    struct IconPose {
        float sx = 1, sy = 1, angle = 0;
        IconTween tsx, tsy, tangle;
    };
    IconPose iconPose_[2];
    double iconResetTime_ = 0;  // Dave and Bambi's and Strident Crisis's way back
    bool hasPsychIcon_[2] = {false, false};
    uint32_t barColor_[2] = {0xFF0000, 0x66FF33};
    bool customBarColors_ = false;
    double holdRefresh_[2][kMaxKeys] = {};
    RenderTexture2D hudRt_{};
    std::string ratingNameOverride_, ratingFcOverride_;
    double speedTweenFrom_ = 1, speedTweenTo_ = 1, speedTweenT_ = 0, speedTweenDur_ = 0;
    std::string speedTweenEase_ = "linear";
    double mustHitSectionFlag_ = 1;
    bool camZoomOnBeat_ = true, cameraZoomsSet_ = false, inCutscene_ = false;
    bool zoomingOn_ = false;  // built-in camera: bops and zoom easing start at the first note hit
    double bopEvery_ = 4;         // the camera bops every this many beats (0: never)
    bool zoomEventBoost_ = false;  // a zoom event is easing defaultCamZoom: the camera follows it 7x faster
    bool vsliceFocus_ = false;     // the chart moves the camera with V-Slice FocusCamera events
    // JS Engine events
    // JS Engine's Camera Twist: camTwist, twisted, camTwistIntensity,
    // camTwistIntensity2, twistAmount and twistShit, which scripts read and set.
    bool camTwist_ = false, twisted_ = false;
    double twistIntensity_ = 0, twistIntensity2_ = 3, twistAmount_ = 1, twistShit_ = 1;
    // Dek Engine's "Camera rotate on": the game camera sways, value 2 degrees
    // each way, value 1 how fast (radians a second of song), until "Camera rotate off".
    bool camRotate_ = false;
    double camRotateSpeed_ = 1, camRotateAngle_ = 0, camRotatePhase_ = 0;
    std::vector<std::string> scriptedEvents_;  // events with a custom_events script of their own
    scene::ShaderPtr invertFx_, glitchFx_, glitchHudFx_;  // Dek Engine's "Invert" and "Glitch Shader add"
    scene::ShaderPtr blockedFx_;                          // SCReboot's "Toggle Blocked Glitch Effect"
    double fakeLenMs_ = -1, fakeLenFrom_ = 0, fakeLenTo_ = 0, fakeLenT_ = 0, fakeLenDur_ = 0;
    double audioLenMs_ = 0;  // the song's audio, 0 without audio
    std::string songNameShown_;  // "Change Song Name" ("" = the chart's title)
    int64_t rainbowEndStep_ = -1;
    scene::ShaderPtr rainbow_;
    struct Notice {
        std::string title, text;
        double t0 = 0;
        int kind = 0;  // 0 credits popup, 1 notification, 2 popup window
    };
    std::vector<Notice> notices_;
    bool popupHold_ = false;  // "Popup": the song waits until it is closed
    bool botEnergyOn_ = false, noEnergy_ = false, usingBotEnergy_ = false;
    double botEnergy_ = 1, energyDrain_ = 1, energyRefill_ = 1, energyCooldown_ = 0;
    float energyAlpha_ = 0;
    bool prevKeys_[kMaxKeys] = {};
    bool keyNow_[kMaxKeys] = {};
    bool prevMouse_[3] = {}, mouseNow_[3] = {};
    Count lastCombo_;
    bool backdrop_ = false;
    std::map<std::string, scene::CharacterPtr> charCache_;  // "slot:name" (Change Character)
    // Replays and touch input
    Replay record_, playback_;
    bool replaying_ = false;
    size_t replayIdx_ = 0;
    void laneDown(int lane, double t);
    void laneUp(int lane, double t);
};

}  // namespace gh
