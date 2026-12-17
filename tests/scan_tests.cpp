// God's Hand of Principality and Demise. Copyright (c) 2026 deatuamae67-crypto.
// All rights reserved; see LICENSE. Forking is not allowed: contribute through issues.

// Finding songs in every mod layout (song_scan.cpp), PulseForge charts, audio
// lengths and assets shared between mods.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <tuple>
#include <vector>

#include "bigit_chart.hpp"
#include "chart.hpp"
#include "chart_binary.hpp"
#include "chart_stream.hpp"
#include "count_charts.hpp"
#include "miniz.h"
#include "common.hpp"
#include "flp_import.hpp"
#include "flp_song.hpp"
#include "flp_count.hpp"
#include "ghx_chart.hpp"
#include "sniff.hpp"
#include "i18n.hpp"
#include "settings.hpp"
#include "json_merge.hpp"
#include "lzma_dec.hpp"
#include "mods_list.hpp"
#include "scene.hpp"
#include "song_scan.hpp"
#include "thr_chart.hpp"
#include "forge_music.hpp"
#include "sha256.hpp"
#ifdef GH_AUDIO_TESTS
#include "forge_fetch.hpp"
#include "net.hpp"
#endif

using namespace gh;
namespace fs = std::filesystem;

extern int g_fail, g_pass;
#define SCHECK(cond)                                                             \
    do {                                                                         \
        if (cond) ++g_pass;                                                      \
        else { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)

namespace {

std::string str(const fs::path& p) {
    auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

void put(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

// A silent 8 kHz mono 8-bit WAV of the given length.
void putWav(const fs::path& p, double seconds) {
    const uint32_t rate = 8000, data = uint32_t(seconds * rate);
    std::string w = "RIFF";
    auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) w += char((v >> (8 * i)) & 0xFF); };
    auto u16 = [&](uint16_t v) { w += char(v & 0xFF); w += char(v >> 8); };
    u32(36 + data);
    w += "WAVEfmt ";
    u32(16);
    u16(1);      // PCM
    u16(1);      // mono
    u32(rate);
    u32(rate);   // bytes per second
    u16(1);
    u16(8);
    w += "data";
    u32(data);
    w.append(data, char(0x80));
    put(p, w);
}

std::string legacyChart(const std::string& song, int notes) {
    std::string s = "{\"song\":{\"song\":\"" + song + "\",\"bpm\":120,\"speed\":2,\"notes\":[{\"mustHitSection\":true,\"sectionNotes\":[";
    for (int i = 0; i < notes; ++i) s += (i ? "," : "") + std::string("[") + std::to_string(500 * i) + "," + std::to_string(i % 4) + ",0]";
    return s + "]}]}}";
}

const SongEntry* byTitle(const SongScan& s, const std::string& title, int nth = 0) {
    for (const SongEntry& e : s.songs)
        if (equalsI(e.title, title) && nth-- == 0) return &e;
    return nullptr;
}

int countTitle(const SongScan& s, const std::string& title) {
    int n = 0;
    for (const SongEntry& e : s.songs) n += equalsI(e.title, title);
    return n;
}

bool endsWith(const std::string& s, const std::string& suf) {
    return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}

const char* kPulseForgeEditor = R"({"format":"pulseforge-editor-chart","version":1,
 "metadata":{"title":"Forge Song","difficulty":"hard","stage":"street","player":"bf","opponent":"pico","girlfriend":"gf"},
 "keyCount":6,"scrollSpeed":2.5,
 "tempos":[{"id":1,"time":0,"bpm":150,"numerator":4,"denominator":4},{"id":2,"time":4000,"bpm":200}],
 "notes":[{"id":2,"time":0,"duration":0,"lane":5,"owner":"player","kind":"normal","payloadId":0},
          {"id":3,"time":100,"duration":400,"lane":1,"owner":"opponent","kind":"normal"},
          {"id":4,"time":200,"duration":0,"lane":2,"owner":"girlfriend","kind":"normal"},
          {"id":5,"time":300,"duration":0,"lane":3,"owner":"player","kind":"Hurt Note"},
          {"id":6,"time":300.4,"duration":0,"lane":3,"owner":"player","kind":"Hurt Note"},
          {"id":7,"time":5000,"duration":5,"lane":0,"owner":"player"}],
 "events":[{"time":1000,"name":"Hey!","value1":"bf","value2":"0.6"},[2000,[["Change Scroll Speed","1.5","0"]]]]})";

void testPulseForgeCharts() {
    Chart c;
    std::string err;
    SCHECK(parseChart(kPulseForgeEditor, "Hard", c, err));
    SCHECK(c.title == "Forge Song");
    SCHECK(c.keys == 6);
    SCHECK(std::fabs(c.speed - 2.5) < 1e-9);
    SCHECK(c.player == "bf" && c.opponent == "pico" && c.gf == "gf" && c.stage == "street");
    SCHECK(c.tempo.size() == 2 && std::fabs(c.bpmAt(4500) - 200) < 1e-9);
    SCHECK(c.notes.size() == 5);  // the two hurt notes 0.4 ms apart are one stacked note
    SCHECK(c.rawNoteCount == 6);
    SCHECK(c.playerNotes == 4 && c.opponentNotes == 2);
    if (c.notes.size() == 5) {
        SCHECK(c.notes[0].side == 1 && c.notes[0].lane == 5);
        SCHECK(c.notes[1].side == 0 && c.notes[1].lane == 1 && std::fabs(c.notes[1].length - 400) < 1e-9);
        SCHECK(c.notes[2].side == 0 && (c.notes[2].flags & kFlagGF));
        SCHECK(c.notes[3].kind == kMine && c.notes[3].stack == 2);
        SCHECK(c.notes[4].length == 0);  // shorter than a step: a tap
    }
    SCHECK(c.events.size() == 2 && c.events[0].name == "Hey!" && c.events[0].v2 == "0.6" &&
           c.events[1].name == "Change Scroll Speed" && c.events[1].v1 == "1.5");

    // Extra keys off: 4 lanes, as for every other chart.
    Chart four;
    SCHECK(parseChart(kPulseForgeEditor, "Hard", four, err, {}, false));
    SCHECK(four.keys == 4 && !four.notes.empty() && four.notes[0].lane == 1);

    // The exported format keeps the scene in "song".
    const char* exported = R"({"format":"pulseforge-chart","version":1,
      "song":{"title":"Fantrack","difficulty":"expert","keyCount":4,"scrollSpeed":1},
      "audio":{"instrumental":"Inst.mp3","vocals":[]},
      "tempos":[{"time":0,"bpm":193.9655,"numerator":4,"denominator":4}],
      "notes":[{"time":725.3,"duration":0,"lane":2,"owner":"player","kind":"normal"},
               {"time":826.6,"duration":0,"lane":1,"owner":"opponent","kind":"normal"}],"events":[]})";
    Chart e;
    SCHECK(parseChart(exported, "Expert", e, err));
    SCHECK(e.title == "Fantrack" && e.keys == 4 && e.notes.size() == 2 && e.playerNotes == 1);

    // Big files are streamed: the same chart read either way.
    const fs::path f = fs::temp_directory_path() / "gh_pulseforge_stream.pfchart.json";
    put(f, kPulseForgeEditor);
    Chart streamed;
    SCHECK(loadChartFile(str(f), "Hard", streamed, err, {}, 1));
    SCHECK(streamed.notes.size() == c.notes.size() && streamed.rawNoteCount == 6 && streamed.keys == 6);
    SCHECK(streamed.playerNotes == 4 && streamed.opponentNotes == 2 && streamed.events.size() == 2);
    if (streamed.notes.size() == 5) {
        SCHECK(streamed.notes[2].side == 0 && (streamed.notes[2].flags & kFlagGF));
        SCHECK(streamed.notes[3].kind == kMine && streamed.notes[3].stack == 2);
    }
    const ChartPeek pk = peekChart(str(f));
    SCHECK(pk.pulseForge && pk.isChart && pk.song == "Forge Song" && pk.difficulty == "hard");
    fs::remove(f);
}

void testAudioSeconds() {
    const fs::path dir = fs::temp_directory_path() / "gh_audio_len";
    fs::remove_all(dir);
    putWav(dir / "a.wav", 3.5);
    SCHECK(std::fabs(audioSeconds(str(dir / "a.wav")) - 3.5) < 0.01);

    // Ogg Vorbis: the rate from the identification header, the length from the last page.
    std::string ogg = "OggS";
    ogg.append(1, '\0');
    ogg.append(1, '\2');
    ogg.append(8, '\0');
    ogg.append(12, '\0');
    ogg += char(1);
    ogg += char(30);
    ogg += "\x01vorbis";
    ogg.append(4, '\0');
    ogg += char(2);
    const uint32_t rate = 44100;
    for (int i = 0; i < 4; ++i) ogg += char((rate >> (8 * i)) & 0xFF);
    ogg.append(2000, 'x');
    ogg += "OggS";
    ogg.append(1, '\0');
    ogg.append(1, '\4');
    const uint64_t granule = uint64_t(rate) * 95;
    for (int i = 0; i < 8; ++i) ogg += char((granule >> (8 * i)) & 0xFF);
    ogg.append(16, '\0');
    put(dir / "b.ogg", ogg);
    SCHECK(std::fabs(audioSeconds(str(dir / "b.ogg")) - 95) < 0.01);

    // MP3: 128 kbps frames after an ID3 tag.
    std::string mp3 = "ID3";
    mp3 += char(4);
    mp3.append(2, '\0');
    mp3 += std::string("\0\0\0\x0A", 4);  // tag of 10 bytes
    mp3.append(10, '\0');
    mp3 += "\xFF\xFB\x90\x00";
    mp3.append(1600000 - mp3.size(), '\0');
    put(dir / "c.mp3", mp3);
    const double secs = audioSeconds(str(dir / "c.mp3"));
    SCHECK(secs > 99 && secs < 101);
    fs::remove_all(dir);
}

// The Mods menu's list (issue #104, K15): modsList.txt's order and switches
// as Psych keeps them, pack.json's details, the order the songs load in, and
// a mod's own settings with the values the player chose.
void testModsList() {
    namespace ml = modslist;
    const fs::path base = fs::temp_directory_path() / "gh_mods_list";
    fs::remove_all(base);
    const fs::path mods = base / "mods";
    auto song = [&](const std::string& mod, const std::string& name) {
        put(mods / mod / "data" / name / (name + ".json"), legacyChart(name, 4));
        put(mods / mod / "songs" / name / "Inst.ogg", "x");
    };
    song("Alpha", "alpha-song");
    song("beta", "beta-song");
    song("Gamma", "gamma-song");
    put(mods / "Alpha" / "pack.json",
        R"({"name": "Alpha Pack", "description": "The first.", "color": [10, 20, 30], "restart": true, "iconFramerate": 12})");
    put(mods / "Alpha" / "pack.png", "png");
    put(mods / "beta" / "pack-pixel.png", "png");
    put(mods / "beta" / "pack.json", R"({"color": [255]})");  // the parts missing: Psych's 0 and 255
    put(mods / "Gamma" / "mod.json", R"({"name": "Gamma Mod"})");
    fs::create_directories(mods / "songs");    // Psych's content of mods/ itself: not a mod
    fs::create_directories(mods / ".hidden");
    put(mods / "modsList.txt", "gamma|0\nalpha|1\nmissing|1\n");

    std::vector<ml::Mod> list = ml::load(str(mods));
    SCHECK(list.size() == 3);
    if (list.size() != 3) return;
    SCHECK(list[0].folder == "Gamma" && !list[0].enabled && list[0].name == "Gamma Mod" && list[0].icon.empty());
    SCHECK(list[1].folder == "Alpha" && list[1].enabled && list[1].name == "Alpha Pack" && list[1].desc == "The first.");
    SCHECK(list[1].color == 0x0A141E && list[1].restart && list[1].iconFps == 12 && endsWith(list[1].icon, "pack.png") && !list[1].pixelIcon);
    SCHECK(list[2].folder == "beta" && list[2].enabled && list[2].name == "beta" && list[2].pixelIcon && list[2].color == 0xFF00FF);
    SCHECK(!list[1].hasSettings && ml::listText(list) == "Gamma|0\nAlpha|1\nbeta|1");
    SCHECK(ml::ignoredFolder("Songs") && ml::ignoredFolder("custom_events") && !ml::ignoredFolder("mymod"));
    // Psych's moves: past the last is the top, above the top the last.
    SCHECK(ml::moveTo(list, 2, 0) == 0 && list[0].folder == "beta" && list[1].folder == "Gamma");
    SCHECK(ml::moveTo(list, 0, -1) == 2 && list[2].folder == "beta" && list[0].folder == "Gamma");
    SCHECK(ml::moveTo(list, 2, 3) == 0 && list[0].folder == "beta");
    SCHECK(ml::moveTo(list, 1, 1) == 1 && ml::listText(list) == "beta|1\nGamma|0\nAlpha|1");
    const std::vector<ml::Entry> parsed = ml::parseList(" a | 0 \n\nb\nc|1\n");
    SCHECK(parsed.size() == 3 && parsed[0].folder == "a" && !parsed[0].on && parsed[1].on && parsed[2].folder == "c");

    // The songs load in the list's order (Gamma's left out while it is off).
    list[1].enabled = true;
    SCHECK(ml::save(str(mods), list));
    std::string text;
    SCHECK(readTextFile(str(mods / "modsList.txt"), text) && text == "beta|1\nGamma|1\nAlpha|1");
    SCHECK(ml::listText(ml::load(str(mods))) == text);
    auto order = [&] {
        SongScan scan;
        scanModsDir(str(mods), scan);
        std::string o;
        for (const SongEntry& e : scan.songs) o += e.title.substr(0, 1);
        return o;
    };
    SCHECK(order() == "BGA");
    // Match the Mods menu for whitespace and conflicting case-insensitive
    // duplicates. The first entry sets both the rank and the switch.
    put(mods / "modsList.txt", " beta | 1 \nBETA|0\n Gamma | 0 \ngamma|1\n");
    SCHECK(ml::listText(ml::load(str(mods))) == "beta|1\nGamma|0\nAlpha|1");
    SCHECK(order() == "BA");
    list[1].enabled = false;
    ml::moveTo(list, 2, 0);
    SCHECK(ml::save(str(mods), list) && order() == "AB");
    fs::remove(mods / "modsList.txt");
    SCHECK(order() == "AGB");  // no list: by name (capitals first), as before

    // A mod's settings, as Psych's ModSettingsSubState reads them.
    const std::vector<ml::Setting> set = ml::readSettings(R"J([
        {"name": "Flashy", "save": "flashy", "type": "bool", "value": true},
        {"name": "Lives", "save": "lives", "type": "int", "value": 3, "min": 1, "max": 5, "format": "%v lives (default %d)"},
        {"name": "Delay", "save": "delay", "type": "float", "value": 0.5, "step": 0.25, "decimals": 2, "min": 0},
        {"name": "Volume", "save": "vol", "type": "percent", "value": 0.5},
        {"name": "Mode", "save": "mode", "type": "string", "options": ["Easy", "Hard", "Insane"]},
        {"name": "Dodge", "save": "dodge", "type": "keybind", "keyboard": "SPACE", "gamepad": "A"},
        {"name": "No tag"}])J");
    SCHECK(set.size() == 6);
    if (set.size() == 6) {
        SCHECK(set[0].type == ml::Setting::Bool && set[0].def.b && set[0].shown(set[0].def) == "ON" && !set[0].stepped(set[0].def, 1).b);
        SCHECK(set[1].shown(set[1].def) == "3 lives (default 3)" && set[1].stepped(set[1].stepped(set[1].stepped(set[1].def, 1), 1), 1).n == 5);
        SCHECK(set[2].stepped(set[2].def, -1).n == 0.25 && set[2].stepped(set[2].stepped(set[2].stepped(set[2].def, -1), -1), -1).n == 0);
        SCHECK(set[3].type == ml::Setting::Percent && set[3].shown(set[3].def) == "50%" && set[3].shown(set[3].stepped(set[3].def, 1)) == "51%");
        ml::Value full = set[3].def;
        full.n = 1;
        SCHECK(set[3].stepped(full, 1).n == 1);  // up to its 100%
        SCHECK(set[4].def.s == "Easy" && set[4].stepped(set[4].def, -1).s == "Insane" && set[4].stepped(set[4].def, 1).s == "Hard");
        SCHECK(set[5].def.kind == ml::Value::Keys && set[5].def.s == "SPACE" && set[5].def.pad == "A" && set[5].shown(set[5].def) == "SPACE");
        SCHECK(set[0].desc.empty() && set[1].desc.empty() && set[0].name == "Flashy");
    }

    // The values chosen, kept by mod beside the game's settings; getModSetting reads them first.
    put(mods / "beta" / "data" / "settings.json",
        R"([{"save": "spd", "type": "float", "value": 1.5}, {"save": "key", "type": "key", "keyboard": "Q"}])");
    SCHECK(ml::folderOf(ml::settingsFile(str(mods), "beta")) == "beta" && ml::load(str(mods))[0].hasSettings == false);
    ml::useFiles(str(base / "modSettings.json"), str(mods));
    ml::Value v;
    SCHECK(ml::lookup("", "beta", "spd", v) && v.kind == ml::Value::Number && v.n == 1.5);
    SCHECK(!ml::lookup("", "beta", "nothing", v) && !ml::lookup("", "nobody", "spd", v));
    ml::Value faster;
    faster.kind = ml::Value::Number;
    faster.n = 2.75;
    ml::choose("Beta", "spd", faster);
    ml::Value rebound;
    rebound.kind = ml::Value::Keys;
    rebound.s = "E", rebound.pad = "NONE";
    ml::choose("beta", "key", rebound);
    SCHECK(ml::saveChosen());
    ml::useFiles(str(base / "modSettings.json"), str(mods));  // read back from the file
    SCHECK(ml::lookup("", "beta", "spd", v) && v.n == 2.75);
    SCHECK(ml::lookup(ml::settingsFile(str(mods), "beta"), "", "key", v) && v.kind == ml::Value::Keys && v.s == "E");
    ml::Value wrongKind;
    wrongKind.kind = ml::Value::Text;
    wrongKind.s = "fast";
    ml::choose("beta", "spd", wrongKind);  // a mod updated since: its default again
    SCHECK(ml::lookup("", "beta", "spd", v) && v.n == 1.5);
    ml::useFiles("", "");
    fs::remove_all(base);
}

void testModLayouts() {
    const fs::path base = fs::temp_directory_path() / "gh_scan_layouts";
    fs::remove_all(base);
    const fs::path mods = base / "mods";

    // A Psych Engine build: charts in assets/preload/data/<song>/ and
    // assets/shared/data/<song>/, audio in assets/songs/<song>/.
    const fs::path game = mods / "packA" / "Game Build";
    const fs::path assets = game / "assets";
    put(assets / "songs" / "foo" / "Inst.ogg", "x");
    put(assets / "songs" / "foo" / "Voices.ogg", "x");
    put(assets / "preload" / "data" / "foo" / "foo.json", legacyChart("Foo", 8));
    put(assets / "preload" / "data" / "foo" / "foo-hard.json", legacyChart("Foo", 12));
    put(assets / "preload" / "data" / "foo" / "dialogue.json", R"({"dialogue":[{"portrait":"bf","text":"hi","speed":0.05}]})");
    put(assets / "songs" / "qux" / "Inst.ogg", "x");
    put(assets / "shared" / "data" / "qux" / "qux.json", legacyChart("Qux", 4));
    put(assets / "shared" / "images" / "stageback.png", "png");
    put(assets / "shared" / "data" / "characters" / "bf.json", R"({"animations":[],"image":"characters/BOYFRIEND","scale":1})");
    // data/charts/<song>/ and a chart straight in data/
    put(assets / "songs" / "bar" / "Inst.ogg", "x");
    put(assets / "data" / "charts" / "bar" / "bar.json", legacyChart("Bar", 5));
    put(assets / "data" / "loose-song.json", legacyChart("Loose Song", 6));
    // The build's mods/ folder holds charts of its own and a mod folder.
    put(game / "mods" / "data" / "global" / "global.json", legacyChart("Global", 3));
    put(game / "mods" / "songs" / "global" / "Inst.ogg", "x");
    put(game / "mods" / "MyMod" / "data" / "baz" / "baz.json", legacyChart("Baz", 7));
    put(game / "mods" / "MyMod" / "songs" / "baz" / "Inst.ogg", "x");
    put(game / "mods" / "MyMod" / "characters" / "pico.json", R"({"animations":[]})");
    // An exported copy of the build deep inside: the same chart is offered once.
    const fs::path exportAssets = game / "export" / "release" / "windows" / "bin" / "assets";
    put(exportAssets / "data" / "foo" / "foo.json", legacyChart("Foo", 8));
    put(exportAssets / "songs" / "foo" / "Inst.ogg", "x");
    // ...and a second, different version of a song: both are offered, with their folder.
    put(exportAssets / "data" / "qux" / "qux.json", legacyChart("Qux", 9));
    put(exportAssets / "songs" / "qux" / "Inst.ogg", "x");

    // A PulseForge chart with its audio; editor projects and autosaves.
    const fs::path packB = mods / "packB";
    put(packB / "chart.json", R"({"format":"pulseforge-chart","version":1,"song":{"title":"Fantrack","difficulty":"expert","keyCount":4},
        "tempos":[{"time":0,"bpm":120}],"notes":[{"time":0,"duration":0,"lane":1,"owner":"player","kind":"normal"}],"events":[]})");
    put(packB / "Inst.mp3", "x");
    put(packB / "autosaves" / "victim-easy.autosave.pfchart.json", kPulseForgeEditor);
    put(packB / "autosaves" / "untitled.autosave.pfchart.json",
        R"({"format":"pulseforge-editor-chart","version":1,"metadata":{"title":"Empty"},"keyCount":4,"notes":[],"events":[]})");
    put(packB / "musical-conversions" / "template.pfm.json", R"({"format":"pulseforge-pfm-source-v1","notes":[],"scrollSpeed":1})");
    put(packB / "images" / "icons" / "icon-pico.png", "png");
    // A recovered chart with only events: nothing to play, no song.
    put(packB / "charts" / "_unknown" / "unknown-1.json",
        R"({"song":{"song":"Mystery","bpm":150,"events":[[100,[["Hey!","",""]]]],"notes":[{"mustHitSection":true,"sectionNotes":[]}]}})");
    // A lone section recovered from a bigger chart plays as a chart.
    put(packB / "charts" / "_fragments" / "frag-1.json",
        R"({"lengthInSteps":16,"mustHitSection":false,"sectionNotes":[[100,0,0],[200,5,0]]})");
    // Title screen and freeplay files in data/ are no songs.
    put(assets / "data" / "title" / "offsets.json", R"({"bpm":102,"song":"freakyMenu","x":0})");

    // Songs without charts: AutoChart for songs, not for sound effects.
    const fs::path packC = mods / "packC" / "loose songs";
    putWav(packC / "Long Song_Inst.wav", 31);
    putWav(packC / "Long Song_Voices.wav", 31);
    putWav(packC / "whoosh.wav", 2);
    putWav(packC / "Inst.wav", 40);  // named after its folder

    SongScan s;
    scanModsDir(str(mods), s);
    if (std::getenv("GH_SCAN_DEBUG"))
        for (const SongEntry& e : s.songs) {
            std::printf("%s | %s | %s | inst %s\n", e.id.c_str(), e.title.c_str(), e.subtitle.c_str(), e.inst.c_str());
            for (size_t i = 0; i < e.diffs.size(); ++i) std::printf("   [%s] %s\n", e.diffs[i].c_str(), e.chartPaths[i].c_str());
        }

    const SongEntry* foo = byTitle(s, "Foo");
    SCHECK(foo && !foo->autoChart && foo->diffs.size() == 2);
    SCHECK(countTitle(s, "Foo") == 1);
    if (foo) {
        SCHECK(foo->chartPaths.size() == 2 && foo->chartPaths[0].find("preload") != std::string::npos);
        SCHECK(endsWith(foo->inst, "assets/songs/foo/Inst.ogg") && endsWith(foo->voices, "Voices.ogg"));
        SCHECK(foo->pack == "packA");
        for (const std::string& d : foo->diffs) SCHECK(!equalsI(d, "Dialogue"));
        bool hasShared = false;
        for (const std::string& r : foo->assetRoots) hasShared |= endsWith(r, "assets/shared/");
        SCHECK(hasShared);
    }
    SCHECK(countTitle(s, "Qux") == 2);
    const SongEntry* qux = byTitle(s, "Qux");
    SCHECK(qux && !qux->autoChart && endsWith(qux->inst, "Inst.ogg"));
    if (const SongEntry* q2 = byTitle(s, "Qux", 1)) SCHECK(q2->subtitle != qux->subtitle);
    SCHECK(!byTitle(s, "Characters"));
    const SongEntry* bar = byTitle(s, "Bar");
    SCHECK(bar && !bar->autoChart && endsWith(bar->inst, "assets/songs/bar/Inst.ogg"));
    const SongEntry* loose = byTitle(s, "Loose Song");
    SCHECK(loose && loose->chartPaths.size() == 1 && endsWith(loose->modRoot, "assets/"));
    SCHECK(byTitle(s, "Global") && byTitle(s, "Baz"));
    if (const SongEntry* baz = byTitle(s, "Baz")) SCHECK(endsWith(baz->inst, "MyMod/songs/baz/Inst.ogg"));

    const SongEntry* fan = byTitle(s, "Fantrack");
    SCHECK(fan && fan->diffs.size() == 1 && fan->diffs[0] == "Expert" && endsWith(fan->inst, "packB/Inst.mp3"));
    const SongEntry* victim = byTitle(s, "Forge Song");
    SCHECK(victim && victim->diffs.size() == 1 && victim->diffs[0] == "Hard (autosave)");  // the chart's own difficulty
    SCHECK(!byTitle(s, "Empty") && !byTitle(s, "Template"));
    SCHECK(!byTitle(s, "Mystery") && !byTitle(s, "Title") && !byTitle(s, "Offsets"));
    const SongEntry* frag = byTitle(s, "Frag");
    SCHECK(frag && frag->chartPaths.size() == 1);
    if (frag && !frag->chartPaths.empty()) {
        Chart fc;
        std::string ferr;
        SCHECK(loadChartFile(frag->chartPaths[0], "Normal", fc, ferr));
        SCHECK(fc.notes.size() == 2 && fc.opponentNotes == 1 && fc.playerNotes == 1);
    }

    const SongEntry* longSong = byTitle(s, "Long Song");
    SCHECK(longSong && longSong->autoChart && endsWith(longSong->inst, "Long Song_Inst.wav") &&
           endsWith(longSong->voices, "Long Song_Voices.wav"));
    SCHECK(byTitle(s, "Loose Songs") && byTitle(s, "Loose Songs")->autoChart);
    SCHECK(!byTitle(s, "Whoosh"));

    std::vector<std::string> ids;
    for (const SongEntry& e : s.songs) ids.push_back(e.id);
    std::sort(ids.begin(), ids.end());
    SCHECK(std::adjacent_find(ids.begin(), ids.end()) == ids.end());

    // Asset folders: the song's own mod first, then the other mods.
    SCHECK(s.packRoots.count("packA") && s.packRoots.count("packB"));
    if (fan) {
        const std::vector<std::string> shared = sharedRootsFor(s, *fan);
        SCHECK(!shared.empty() && endsWith(shared.front(), "packB/"));
        bool packA = false;
        for (const std::string& r : shared) packA |= endsWith(r, "MyMod/") || endsWith(r, "assets/shared/");
        SCHECK(packA);
    }

    // The song's own folders first; another mod's files only through find().
    scene::Files files;
    files.setRoots({str(packB) + "/"});
    files.setSharedRoots(fan ? sharedRootsFor(s, *fan) : std::vector<std::string>{});
    SCHECK(endsWith(files.find("images/icons/icon-pico.png"), "packB/images/icons/icon-pico.png"));
    SCHECK(endsWith(files.find("characters/pico.json"), "MyMod/characters/pico.json"));
    SCHECK(endsWith(files.find("images/stageback.png"), "assets/shared/images/stageback.png"));
    SCHECK(files.find("characters/nobody.json").empty());
    SCHECK(files.list("characters", ".json").empty());  // scripts of other mods never run

    // A disabled mod is left out.
    put(mods / "modsList.txt", "packC|0\n");
    SongScan off;
    scanModsDir(str(mods), off);
    SCHECK(!byTitle(off, "Long Song") && byTitle(off, "Foo"));
    fs::remove_all(base);
}

// A small FL Studio project: an FPC channel with a chart in pattern 1
// ("hard"), one note in pattern 2 ("easy"), a melody in pattern 3, and a
// second channel whose notes are not the chart's.
std::string makeFlp() {
    std::string ev;
    auto byte = [&](uint8_t id, uint8_t v) { ev += char(id); ev += char(v); };
    auto word = [&](uint8_t id, uint16_t v) { ev += char(id); ev += char(v & 255); ev += char(v >> 8); };
    auto dword = [&](uint8_t id, uint32_t v) {
        ev += char(id);
        for (int i = 0; i < 4; ++i) ev += char((v >> (8 * i)) & 255);
    };
    auto array = [&](uint8_t id, const std::string& data) {
        ev += char(id);
        size_t n = data.size();
        do {
            uint8_t c = uint8_t(n & 0x7F);
            n >>= 7;
            if (n) c |= 0x80;
            ev += char(c);
        } while (n);
        ev += data;
    };
    auto utf16 = [](const std::string& a) {
        std::string w;
        for (char c : a) { w += c; w += char(0); }
        return w + std::string(2, '\0');
    };
    struct N { uint32_t t; uint16_t ch; uint32_t dur, pitch; uint8_t vel; };
    auto notes = [](const std::vector<N>& v) {
        std::string d;
        for (const N& n : v) {
            std::string r(24, '\0');
            for (int i = 0; i < 4; ++i) r[size_t(i)] = char((n.t >> (8 * i)) & 255);
            r[6] = char(n.ch & 255);
            for (int i = 0; i < 4; ++i) r[size_t(8 + i)] = char((n.dur >> (8 * i)) & 255);
            for (int i = 0; i < 4; ++i) r[size_t(12 + i)] = char((n.pitch >> (8 * i)) & 255);
            r[21] = char(n.vel);
            d += r;
        }
        return d;
    };
    array(0xC7, "20.8.4.2576");
    dword(0x9C, 150000);  // 150 BPM
    array(0xC2, utf16("Forge Test"));
    word(0x40, 0);
    array(0xC9, utf16("FPC"));
    word(0x40, 1);
    array(0xC9, utf16("3x Osc"));
    byte(0x1C, 3);
    word(0x41, 1);
    array(0xC1, utf16("hard"));
    word(0x41, 2);
    array(0xC1, utf16("easy"));
    word(0x41, 1);
    array(0xE0, notes({{0, 0, 24, 54, 100},     // camera on the opponent
                       {0, 0, 24, 60, 100},     // opponent left
                       {96, 0, 24, 61, 100},    // opponent down, one beat in
                       {384, 0, 24, 53, 100},   // section 1: camera on the player
                       {384, 0, 96, 48, 100},   // player left, held a beat
                       {480, 0, 48, 51, 50},    // player right, soft: a hold
                       {768, 0, 24, 58, 100},   // section 2: the player's alt animation
                       {768, 0, 24, 49, 100},   // player down
                       {100, 1, 24, 60, 100}}));  // another channel: not the chart
    word(0x41, 2);
    array(0xE0, notes({{0, 0, 24, 50, 100}}));
    word(0x41, 3);
    array(0xE0, notes({{0, 0, 96, 65, 100}, {96, 0, 96, 67, 100}, {192, 0, 96, 69, 100}, {288, 0, 96, 60, 100},
                       {384, 0, 96, 72, 100}, {480, 0, 96, 71, 100}, {576, 0, 96, 64, 100}}));
    std::string f = "FLhd";
    auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) f += char((v >> (8 * i)) & 255); };
    u32(6);
    f += std::string("\0\0\x02\0", 4);
    f += char(96);
    f += char(0);
    f += "FLdt";
    u32(uint32_t(ev.size()));
    return f + ev;
}

// A song arranged in FL Studio: a sampler channel (its file names it), a
// synth the user renamed, and pattern 1 placed twice on the playlist - the
// second clip cut to its ticks 96 to 288.
std::string makeFlpSong(size_t clipSize) {
    std::string ev;
    auto word = [&](uint8_t id, uint16_t v) { ev += char(id); ev += char(v & 255); ev += char(v >> 8); };
    auto dword = [&](uint8_t id, uint32_t v) {
        ev += char(id);
        for (int i = 0; i < 4; ++i) ev += char((v >> (8 * i)) & 255);
    };
    auto array = [&](uint8_t id, const std::string& data) {
        ev += char(id);
        size_t n = data.size();
        do {
            uint8_t c = uint8_t(n & 0x7F);
            n >>= 7;
            if (n) c |= 0x80;
            ev += char(c);
        } while (n);
        ev += data;
    };
    auto utf16 = [](const std::string& a) {
        std::string w;
        for (char c : a) { w += c; w += char(0); }
        return w + std::string(2, '\0');
    };
    auto le = [](uint32_t v, int n) {
        std::string r;
        for (int i = 0; i < n; ++i) r += char((v >> (8 * i)) & 255);
        return r;
    };
    array(0xC7, clipSize == 60 ? "21.2.3.4004" : "20.8.4.2576");
    dword(0x9C, 120000);
    word(0x40, 0);
    array(0xC4, utf16("C:\\Samples\\Kick 01.wav"));
    word(0x40, 1);
    array(0xC9, utf16("3x Osc"));
    array(0xCB, utf16("Lead"));
    word(0x41, 1);
    std::string notes;
    auto note = [&](uint32_t t, uint16_t ch, uint32_t pitch) {
        std::string r(24, '\0');
        r.replace(0, 4, le(t, 4));
        r.replace(6, 2, le(ch, 2));
        r.replace(8, 4, le(24, 4));
        r.replace(12, 4, le(pitch, 4));
        r[21] = char(100);
        notes += r;
    };
    note(0, 0, 60);
    note(96, 1, 72);
    note(192, 0, 60);
    note(288, 1, 74);
    array(0xE0, notes);
    std::string clips;
    auto clip = [&](uint32_t pos, uint32_t len, float start) {
        std::string c(clipSize, '\0');
        c.replace(0, 4, le(pos, 4));
        c.replace(4, 2, le(20480, 2));
        c.replace(6, 2, le(20480 + 1, 2));
        c.replace(8, 4, le(len, 4));
        c.replace(12, 2, le(499, 2));
        uint32_t bits;
        std::memcpy(&bits, &start, 4);
        c.replace(24, 4, le(bits, 4));
        clips += c;
    };
    clip(0, 384, 0);
    clip(768, 192, 96);
    array(0xE9, clips);
    word(0x40, 2);  // after the mixer: not a channel
    std::string f = "FLhd";
    f += le(6, 4) + std::string("\0\0\x02\0", 4) + char(96) + char(0) + "FLdt" + le(uint32_t(ev.size()), 4);
    return f + ev;
}

void testFlpSong() {
    for (size_t size : {size_t(32), size_t(60)}) {
        FlpProject p;
        std::string err;
        SCHECK(readFlp(makeFlpSong(size), p, err));
        SCHECK(p.channels.size() >= 2 && p.channels[0].name == "Kick 01.wav" && p.channels[1].name == "Lead");
        SCHECK(p.playlist.size() == 2 && p.playlist[1].position == 768 && p.playlist[1].start == 96 && p.playlist[1].pattern == 1);
        const std::vector<FlpNote> kick = flpSongNotes(p, 0), lead = flpSongNotes(p, 1);
        // Kick: 0 and 192 (first clip), 192 -> 768 + 96 (second clip, from tick 96).
        SCHECK(kick.size() == 3 && kick[0].time == 0 && kick[1].time == 192 && kick[2].time == 864);
        // Lead: 96 and 288 (first clip), 96 -> 768 (second); 288 is past the second clip.
        SCHECK(lead.size() == 3 && lead[0].time == 96 && lead[1].time == 288 && lead[2].time == 768 && lead[2].pitch == 72);
        SCHECK(flpSongNotes(p, -1).size() == 6);
    }
}

// An FL Studio 26 project as issue #36's song is saved: a 0xAC event (a
// dword, then text a byte long), clips of 88 bytes whose window in the
// pattern is in whole ticks (-1: from its start), the player's and the
// opponent's instruments each with an "(Alt)" twin, stacked notes, holds and
// portamento. Without `playlist`, its patterns play one after another;
// `audioOnly`: a playlist with an audio clip and no pattern clips;
// `stepsPerBeat`: the time signature's steps per beat (0: not saved, 4).
std::string makeFl26Song(bool playlist, bool audioOnly = false, int stepsPerBeat = 0) {
    std::string ev;
    auto word = [&](uint8_t id, uint16_t v) { ev += char(id); ev += char(v & 255); ev += char(v >> 8); };
    auto dword = [&](uint8_t id, uint32_t v) {
        ev += char(id);
        for (int i = 0; i < 4; ++i) ev += char((v >> (8 * i)) & 255);
    };
    auto array = [&](uint8_t id, const std::string& data) {
        ev += char(id);
        size_t n = data.size();
        do {
            uint8_t c = uint8_t(n & 0x7F);
            n >>= 7;
            if (n) c |= 0x80;
            ev += char(c);
        } while (n);
        ev += data;
    };
    auto utf16 = [](const std::string& a) {
        std::string w;
        for (char c : a) { w += c; w += char(0); }
        return w + std::string(2, '\0');
    };
    auto le = [](uint32_t v, int n) {
        std::string r;
        for (int i = 0; i < n; ++i) r += char((v >> (8 * i)) & 255);
        return r;
    };
    array(0xC7, "26.1.3.5570");
    dword(0x9C, 150000);  // 150 BPM
    if (stepsPerBeat) {
        ev += char(0x12);  // steps per beat (a byte event)
        ev += char(stepsPerBeat);
    }
    {
        const std::string t = utf16("Arp");  // read as a plain dword, the stream would be lost here
        ev += char(0xAC);
        ev += le(7, 4);
        ev += char(t.size());
        ev += t;
    }
    array(0xC2, utf16("Twenty Six"));
    const char* names[] = {"Boyfriend", "Boyfriend (Alt)", "Dad", "Metronome"};
    for (uint16_t ch = 0; ch < 4; ++ch) {
        word(0x40, ch);
        array(0xC9, utf16("Sampler"));
        array(0xCB, utf16(names[ch]));
    }
    std::string notes;
    auto note = [&](uint32_t t, uint16_t ch, uint32_t dur, uint8_t pitch, uint8_t vel, bool porta) {
        std::string r(24, '\0');
        r.replace(0, 4, le(t, 4));
        r.replace(6, 2, le(ch, 2));
        r.replace(8, 4, le(dur, 4));
        r[12] = char(pitch);
        if (porta) r[19] = char(0x10);
        r[21] = char(vel);
        notes += r;
    };
    word(0x41, 1);
    for (int k = 0; k < 3; ++k) note(0, 0, 24, 48, 100, false);  // three notes on one another
    note(0, 2, 24, 61, 100, false);    // the opponent's down (61 % 4 = 1)
    note(48, 1, 24, 50, 100, false);   // the player's up, on its Alt channel
    note(96, 0, 192, 63, 100, false);  // right, two beats long: held 192 - 24 ticks
    note(144, 2, 48, 52, 32, false);   // soft: held 48 - 24 ticks
    note(192, 0, 24, 49, 100, true);   // portamento: the alt animation
    array(0xE0, notes);
    notes.clear();
    word(0x41, 2);
    note(0, 2, 24, 62, 100, false);
    array(0xE0, notes);
    if (playlist) {
        std::string clips;
        auto clip = [&](uint32_t pos, uint16_t item, uint32_t len, int32_t start, int32_t end) {
            std::string c(88, '\0');
            c.replace(0, 4, le(pos, 4));
            c.replace(4, 2, le(20480, 2));
            c.replace(6, 2, le(item, 2));
            c.replace(8, 4, le(len, 4));
            c.replace(12, 2, le(499, 2));
            c.replace(24, 4, le(uint32_t(start), 4));
            c.replace(28, 4, le(uint32_t(end), 4));
            clips += c;
        };
        if (!audioOnly) {
            clip(0, 20481, 384, -1, -1);    // pattern 1, whole
            clip(384, 20481, 96, 48, 144);  // pattern 1's ticks 48 to 144
        }
        clip(500, 3, 200, -1, -1);  // an audio clip: no notes
        if (!audioOnly) clip(768, 20482, 384, -1, -1);  // pattern 2
        array(0xE9, clips);
    }
    array(0xE1, std::string(16, '\0'));  // the mixer: no channels after it
    word(0x40, 9);
    std::string f = "FLhd";
    f += le(6, 4) + std::string("\0\0\x04\0", 4) + char(96) + char(0) + "FLdt" + le(uint32_t(ev.size()), 4);
    return f + ev;
}

// Two patterns and no playlist: pattern 1 two bars long by its second
// channel's last note alone (tick 700, the opponent's), pattern 2 a player's
// note at its start - at 768 ticks, 3200 ms at 150 BPM.
std::string makeFlpTwoPatterns() {
    std::string ev;
    auto le = [](uint32_t v, int n) {
        std::string r;
        for (int i = 0; i < n; ++i) r += char((v >> (8 * i)) & 255);
        return r;
    };
    auto array = [&](uint8_t id, const std::string& data) {
        ev += char(id);
        size_t n = data.size();
        do {
            uint8_t c = uint8_t(n & 0x7F);
            n >>= 7;
            if (n) c |= 0x80;
            ev += char(c);
        } while (n);
        ev += data;
    };
    auto utf16 = [](const std::string& a) {
        std::string w;
        for (char c : a) { w += c; w += char(0); }
        return w + std::string(2, '\0');
    };
    auto note = [&](uint32_t t, uint16_t ch, uint8_t pitch) {
        std::string r(24, '\0');
        r.replace(0, 4, le(t, 4));
        r.replace(6, 2, le(ch, 2));
        r.replace(8, 4, le(24, 4));
        r[12] = char(pitch);
        r[21] = char(100);
        return r;
    };
    array(0xC7, "21.2.3.4004");
    ev += char(0x9C) + le(150000, 4);  // 150 BPM
    for (uint16_t ch = 0; ch < 2; ++ch) {
        ev += char(0x40) + le(ch, 2);
        array(0xC9, utf16("Sampler"));
        array(0xCB, utf16(ch ? "Dad" : "Boyfriend"));
    }
    ev += char(0x41) + le(1, 2);
    array(0xE0, note(0, 0, 48) + note(700, 1, 60));
    ev += char(0x41) + le(2, 2);
    array(0xE0, note(0, 0, 49));
    array(0xE1, std::string(16, '\0'));  // the mixer
    return "FLhd" + le(6, 4) + std::string("\0\0\x04\0", 4) + char(96) + char(0) + "FLdt" + le(uint32_t(ev.size()), 4) + ev;
}

// A whole FL Studio project as one chart (issue #36's song): every note of
// every channel, through every clip of the playlist, counted.
// The FL Studio note counter (issue #97): a project whose playlist has a
// muted clip, a clip stacked on another, one starting under another of its
// pattern, a window from the middle of its pattern, a clip past its
// pattern's last bar, an audio clip and a pattern with no notes; a second
// arrangement; stacked copies of a note.
struct FlpCountClip {
    uint32_t pos, len;
    uint16_t item;  // 20480 + the pattern (20480 or less: audio)
    int32_t start;  // -1: from the pattern's start
    bool muted;
};
std::string makeFlpCount(int current, bool playlists, bool emptyList = false) {
    std::string ev;
    auto le = [](uint32_t v, int n) {
        std::string r;
        for (int i = 0; i < n; ++i) r += char((v >> (8 * i)) & 255);
        return r;
    };
    auto word = [&](uint8_t id, uint16_t v) { ev += char(id) + le(v, 2); };
    auto array = [&](uint8_t id, const std::string& data) {
        ev += char(id);
        size_t n = data.size();
        do {
            uint8_t c = uint8_t(n & 0x7F);
            n >>= 7;
            if (n) c |= 0x80;
            ev += char(c);
        } while (n);
        ev += data;
    };
    auto utf16 = [](const std::string& a) {
        std::string w;
        for (char c : a) { w += c; w += char(0); }
        return w + std::string(2, '\0');
    };
    auto notes = [&](std::initializer_list<std::array<uint32_t, 4>> v) {  // tick, channel, key, length
        std::string d;
        for (const auto& n : v) {
            std::string r(24, '\0');
            r.replace(0, 4, le(n[0], 4));
            r.replace(6, 2, le(n[1], 2));
            r.replace(8, 4, le(n[3], 4));
            r.replace(12, 2, le(n[2], 2));
            r[21] = char(100);
            d += r;
        }
        return d;
    };
    auto clips = [&](std::initializer_list<FlpCountClip> v) {
        std::string d;
        for (const FlpCountClip& c : v) {
            std::string r(88, '\0');
            r.replace(0, 4, le(c.pos, 4));
            r.replace(4, 2, le(20480, 2));
            r.replace(6, 2, le(c.item, 2));
            r.replace(8, 4, le(c.len, 4));
            r.replace(18, 2, le(c.muted ? 0x2040 : 0x40, 2));
            r.replace(24, 4, le(uint32_t(c.start), 4));
            d += r;
        }
        return d;
    };
    array(0xC7, "26.1.3.5570");
    ev += char(0xAC) + le(7, 4) + char(4) + std::string("\1\2\3\4", 4);  // FL Studio 25+: a dword, then 4 bytes
    word(0x41, 1);
    array(0xC1, utf16("Lead"));
    array(0xE0, notes({{0, 0, 60, 24}, {0, 0, 60, 24}, {0, 0, 64, 24}, {96, 0, 60, 24}}));  // a stacked copy at 0
    array(0xE0, notes({{192, 0, 62, 24}, {288, 0, 60, 24}}));  // the same pattern's notes in a second event
    word(0x41, 2);
    array(0xE0, notes({{0, 1, 50, 24}, {96, 1, 52, 24}}));
    if (playlists) {
        word(0x63, 0);
        array(0xF1, utf16("Arrangement"));
        array(0xE9, emptyList ? std::string() : clips({{0, 384, 20481, -1, false},     // plays all six notes
                                                       {0, 384, 20481, -1, false},     // stacked on it: nothing
                                                       {192, 384, 20481, 0, false},    // starts under the first: from 384
                                                       {1000, 96, 20481, 96, false},   // ticks 96-192 of the pattern
                                                       {2000, 384, 20481, -1, true},   // muted
                                                       {0, 384, 20483, -1, false},     // pattern 3: no notes
                                                       {500, 384, 20480, -1, false},   // an audio clip
                                                       {3000, 800, 20481, -1, false}}));  // past the pattern's last bar
        word(0x63, 1);
        array(0xE9, clips({{0, 384, 20482, -1, false}}));
        word(0x64, uint16_t(current));  // FL Studio saves the open arrangement last
    }
    return "FLhd" + le(6, 4) + std::string("\0\0\x04\0", 4) + char(96) + char(0) + "FLdt" + le(uint32_t(ev.size()), 4) + ev;
}

void testFlpCount() {
    i18n::setLanguage("en", "", "");  // the report in English
    const fs::path base = fs::temp_directory_path() / "gh_flp_count";
    fs::remove_all(base);
    put(base / "song.flp", makeFlpCount(0, true));
    put(base / "second.flp", makeFlpCount(1, true));
    put(base / "patterns.flp", makeFlpCount(0, false));
    put(base / "empty.flp", makeFlpCount(0, true, true));
    std::string err;
    FlpCountResult r;
    std::vector<double> progress;
    SCHECK(flpCountNotes(str(base / "song.flp"), r, err, {}, [&](double v) { progress.push_back(v); }));
    SCHECK(r.version == "26.1.3.5570" && r.ppq == 96 && r.noteRecords == 8 && r.playlist && r.arrangements == 2 && r.arrangement == 0);
    SCHECK(r.clipRecord == 88 && r.clips == 7 && r.muted == 1 && r.silent == 1 && r.cut == 1 && r.longer == 1 && r.otherClips == 1);
    // Played: the first clip's 6, the cut one's 2 (ticks 192 and 288), the
    // window's 1, the long one's 6; unique, each clip less the copy it takes.
    SCHECK(r.played == Count(15) && r.uniquePlayed == Count(13) && r.everyClip == Count(31));
    SCHECK(r.bars == 10);  // to tick 3800, the long clip's end
    SCHECK(r.unused == std::vector<int>{2} && r.emptyPlayed == std::vector<int>{3});
    SCHECK(r.patterns.size() == 3 && r.patterns[0].number == 1 && r.patterns[0].name == "Lead" && r.patterns[0].notes == 6 &&
           r.patterns[0].unique == 5 && r.patterns[0].clips == 6 && r.patterns[1].clips == 0 && r.patterns[2].notes == 0);
    SCHECK(!progress.empty() && progress.back() == 1.0 && std::is_sorted(progress.begin(), progress.end()));
    const std::vector<std::string> lines = flpCountReport(r, "song.flp");
    auto has = [&](const std::string& t) {
        return std::any_of(lines.begin(), lines.end(), [&](const std::string& l) { return l.find(t) != std::string::npos; });
    };
    SCHECK(has("Notes FL Studio plays: 15") && has("Unique notes: 13 (2 stacked copies") && has("Muted clips: 1 (left out") &&
           has("1 play nothing, 1 play only past it") && has(": 31") && has("never play: 2") && has("with no notes: 3") &&
           has("Length: 10 bars") && has("Pattern 1 \"Lead\": 6 notes (5 unique), 6 clips, 1 muted, 1 silent, 1 cut - plays 15 (13 unique)"));
    // Muted clips counted when asked: the muted one plays its 6 notes (5 unique).
    FlpCountOptions withMuted;
    withMuted.skipMuted = false;
    SCHECK(flpCountNotes(str(base / "song.flp"), r, err, withMuted) && r.played == Count(21) && r.uniquePlayed == Count(18) &&
           r.everyClip == Count(31) && r.muted == 1);
    // The second arrangement open: pattern 2 plays, pattern 1 does not.
    SCHECK(flpCountNotes(str(base / "second.flp"), r, err) && r.arrangement == 1 && r.clips == 1 && r.played == Count(2) &&
           r.unused == std::vector<int>{1} && r.emptyPlayed.empty() && r.bars == 1);
    // No playlist (or an empty one): each pattern once, one after another.
    for (const char* f : {"patterns.flp", "empty.flp"}) {
        SCHECK(flpCountNotes(str(base / f), r, err) && !r.playlist && r.played == Count(8) && r.uniquePlayed == Count(7) &&
               r.everyClip == Count(8) && r.bars == 2 && r.unused.empty());
        const std::vector<std::string> once = flpCountReport(r, f, false);
        SCHECK(std::find(once.begin(), once.end(), "No playlist: each pattern counted once, one after another") != once.end() &&
               std::find(once.begin(), once.end(), "Notes: 8") != once.end() && once.back().rfind("Counted in ", 0) == 0);
    }
    // The SHA-256 too, when asked; a file cut short, not an FL project, or stopped: refused.
    FlpCountOptions sha;
    sha.sha256 = true;
    std::string hex;
    SCHECK(flpCountNotes(str(base / "song.flp"), r, err, sha) && sha256File(str(base / "song.flp"), hex) && r.sha256 == hex);
    const std::string whole = makeFlpCount(0, true);
    put(base / "cut.flp", whole.substr(0, whole.size() - 40));
    SCHECK(!flpCountNotes(str(base / "cut.flp"), r, err) && err == "an FL Studio project cut short");
    put(base / "nope.flp", "MThd not an FL project");
    SCHECK(!flpCountNotes(str(base / "nope.flp"), r, err) && err == "not an FL Studio project");
    SCHECK(!flpCountNotes(str(base / "missing.flp"), r, err));
    std::atomic<bool> stop{true};
    FlpCountOptions stopped;
    stopped.stop = &stop;
    SCHECK(!flpCountNotes(str(base / "song.flp"), r, err, stopped) && err == "stopped");
    fs::remove_all(base);
}

void testFlpWholeSong() {
    // Where a clip starts in its pattern: whole ticks from FL Studio 20,
    // -1 for none; a float before.
    {
        auto bytes = [](uint32_t v) { return std::array<unsigned char, 4>{uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)}; };
        float f = 96.0f;
        uint32_t fb;
        std::memcpy(&fb, &f, 4);
        SCHECK(flpClipOffset(bytes(0xFFFFFFFFu).data()) == 0 && flpClipOffset(bytes(48).data()) == 48 &&
               flpClipOffset(bytes(fb).data()) == 96);
    }
    // The pattern reader finds its way through the 0xAC event and the 88-byte clips.
    {
        FlpProject p;
        std::string err;
        SCHECK(readFlp(makeFl26Song(true), p, err));
        SCHECK(p.title == "Twenty Six" && p.ppqn == 96 && std::fabs(p.bpm - 150) < 1e-9);
        SCHECK(p.playlist.size() == 3 && p.playlist[0].start == 0 && p.playlist[1].start == 48 && p.playlist[1].position == 384 &&
               p.playlist[2].pattern == 2);
        SCHECK(p.channels.size() >= 3 && p.channels[1].name == "Boyfriend (Alt)" && p.channels[2].name == "Dad");
    }
    const fs::path base = fs::temp_directory_path() / "gh_flp_whole";
    fs::remove_all(base);
    put(base / "song.flp", makeFl26Song(true));
    put(base / "loose.flp", makeFl26Song(false));
    std::string err;
    Chart c;
    FlpSongStats st;
    std::vector<double> progress;
    SCHECK(flpSongToChart(str(base / "song.flp"), c, err, {}, &st, [&](double v) { progress.push_back(v); }));
    SCHECK(st.version == "26.1.3.5570" && st.ppq == 96 && std::fabs(st.bpm - 150) < 1e-9 && st.noteRecords == 9 && st.clips == 3 &&
           st.cells == 9);
    SCHECK(st.notes == Count(11) && st.player == Count(8) && st.opponent == Count(3) && st.channels.size() == 3);
    SCHECK(!progress.empty() && progress.back() == 1.0);
    SCHECK(c.title == "Twenty Six" && c.keys == 4 && std::fabs(c.speed - 3.0) < 1e-9 && c.playerNotes == Count(8) &&
           c.opponentNotes == Count(3) && c.notes.size() == 9);
    // 96 ticks a beat at 150 BPM: 400 ms a beat, 4.1667 ms a tick.
    struct Want { double ms; int side, lane; double hold; bool alt; uint64_t count; };
    const Want want[] = {{0, 0, 1, 0, false, 1},     {0, 1, 0, 0, false, 3},       {200, 1, 2, 0, true, 1},
                         {400, 1, 3, 700, false, 1}, {600, 0, 0, 100, false, 1},   {800, 1, 1, 0, true, 1},
                         {1600, 1, 2, 0, true, 1},   {1800, 1, 3, 700, false, 1}, {3200, 0, 2, 0, false, 1}};
    bool all = c.notes.size() == std::size(want);
    for (const Want& w : want) {
        const Note* n = nullptr;
        for (const Note& k : c.notes)
            if (std::fabs(k.time - w.ms) < 1e-6 && k.side == w.side && k.lane == w.lane) n = &k;
        all = all && n && std::fabs(n->length - w.hold) < 1e-3 && bool(n->flags & kFlagAlt) == w.alt && c.countOf(*n) == Count(w.count);
    }
    SCHECK(all);
    // Bars of four beats, the camera on the side with more notes in each.
    SCHECK(c.sections.size() == 3 && c.sections[0].mustHit && c.sections[1].mustHit && !c.sections[2].mustHit);
    SCHECK(c.focusAt(100) == 1 && c.focusAt(3300) == 0);
    // The sides given by channel.
    Chart swapped;
    FlpSongOptions opt;
    opt.playerChannels = {2};
    opt.opponentChannels = {0, 1};
    SCHECK(flpSongToChart(str(base / "song.flp"), swapped, err, opt) && swapped.playerNotes == Count(3) && swapped.opponentNotes == Count(8));
    // No playlist: the patterns one after another, a bar each at least.
    Chart loose;
    FlpSongStats ls;
    SCHECK(flpSongToChart(str(base / "loose.flp"), loose, err, {}, &ls) && ls.notes == Count(9) && loose.playerNotes == Count(6) &&
           loose.opponentNotes == Count(3));
    SCHECK(!loose.notes.empty() && std::fabs(loose.notes.back().time - 1600) < 1e-6);  // pattern 2 at the second bar
    // "song.flp#playlist" through the chart loader, and to every format that
    // holds its counts.
    std::string file;
    int pat = 0;
    SCHECK(flpChartPath("a/song.flp#playlist", file, pat) && file == "a/song.flp" && pat == kFlpWholeSong);
    Chart viaLoader;
    SCHECK(loadChartFile(str(base / "song.flp") + "#playlist", "Normal", viaLoader, err) && viaLoader.playerNotes == Count(8) &&
           viaLoader.opponentNotes == Count(3) && viaLoader.notes.size() == 9);
    for (const char* ext : {".ghn", ".ghb", ".ghac"}) {  // the game's old formats: never written (issue #114)
        const std::string out = str(base / (std::string("song") + ext));
        SCHECK(convertChartFile(str(base / "song.flp") + "#playlist", out) != 0 && !fs::exists(out));
    }
    // This playlist has nine physical cells and eleven counted notes.
    // GHX must not expand the two implied occurrences. Keep the legacy
    // formats' count-preserving round trips and test explicit GHX refusal.
    SCHECK(convertChartFile(str(base / "song.flp") + "#playlist", str(base / "song.ghx")) != 0 &&
           !fs::exists(base / "song.ghx"));
    for (const char* ext : {".ghc", ".bin"}) {
        const std::string out = str(base / (std::string("song") + ext));
        SCHECK(convertChartFile(str(base / "song.flp") + "#playlist", out) == 0);
        Chart back;
        SCHECK(loadChartFile(out, "Normal", back, err) && back.playerNotes == Count(8) && back.opponentNotes == Count(3));
        if (std::string(ext) != ".bin") {  // the (Alt) channel's notes and the portamento one keep their alt animation (FNC1 keeps none)
            size_t alts = 0;
            for (const Note& n : back.notes) alts += (n.flags & kFlagAlt) ? 1 : 0;
            SCHECK(alts == 3);
        }
    }
    // --offset moves the whole chart (its audio starts earlier), --title names it.
    {
        const auto rejected = base / "moved.ghx";
        SCHECK(convertChartFile(str(base / "song.flp") + "#playlist", str(rejected), "Moved", 1000) != 0 && !fs::exists(rejected));
        const std::string out = str(base / "moved.ghc");
        SCHECK(convertChartFile(str(base / "song.flp") + "#playlist", out, "Moved", 1000) == 0);
        Chart moved;
        SCHECK(loadChartFile(out, "Normal", moved, err) && moved.title == "Moved" && moved.notes.size() == c.notes.size() &&
               moved.playerNotes == Count(8));
        bool shifted = moved.notes.size() == c.notes.size();
        for (size_t i = 0; shifted && i < c.notes.size(); ++i) shifted = std::fabs(moved.notes[i].time - c.notes[i].time - 1000) < 1e-6;
        SCHECK(shifted);
        // A Psych-based chart needs a section before the moved notes.
        SCHECK(std::any_of(moved.sections.begin(), moved.sections.end(), [](const SectionInfo& x) { return std::fabs(x.timeMs - 1000) < 1e-6; }));
        // The beats moved with the notes (issue #52): each note on the beat it
        // had, a whole number of beats later, though 1000 ms is not one.
        SCHECK(std::fmod(1000 * c.tempo[0].bpm / 60000.0, 1.0) > 0.01);
        bool onBeats = moved.notes.size() == c.notes.size() && !moved.notes.empty() && !c.notes.empty();
        const double lead = onBeats ? moved.beatAt(moved.notes[0].time) - c.beatAt(c.notes[0].time) : 0.0;
        for (size_t i = 0; onBeats && i < c.notes.size(); ++i) {
            const double d = moved.beatAt(moved.notes[i].time) - c.beatAt(c.notes[i].time);
            onBeats = std::fabs(d - lead) < 1e-6 && std::fabs(d - std::round(d)) < 1e-6;
        }
        SCHECK(onBeats && lead >= 1);
        // A JSON and a GHC made from that GHC keep that tempo too (their
        // sections carry it): a section of their own before the moved ones.
        for (const char* ext : {".json", "-again.ghc"}) {
            const std::string again = str(base / (std::string("moved") + ext));
            Chart back;
            SCHECK(convertChartFile(out, again) == 0 && loadChartFile(again, "Normal", back, err) && back.tempo.size() == moved.tempo.size());
            bool same = back.tempo.size() == moved.tempo.size() && back.notes.size() == moved.notes.size();
            for (size_t i = 0; same && i < back.tempo.size(); ++i)
                same = std::fabs(back.tempo[i].timeMs - moved.tempo[i].timeMs) < 1e-3 && std::fabs(back.tempo[i].bpm - moved.tempo[i].bpm) < 1e-6;
            for (size_t i = 0; same && i < back.notes.size(); ++i) same = std::fabs(back.beatAt(back.notes[i].time) - moved.beatAt(moved.notes[i].time)) < 1e-6;
            SCHECK(same);
        }
        const std::string ghc = str(base / "earlier.ghc");  // and from a .ghx, moved earlier
        SCHECK(convertChartFile(str(base / "song.ghc"), ghc, "", -500) == 0);
        Chart earlier;
        SCHECK(loadChartFile(ghc, "Normal", earlier, err) && !earlier.notes.empty() && std::fabs(earlier.notes.back().time - (c.notes.back().time - 500)) < 1e-3);
        // --bpm: the song's tempo, as SNIFF asks for it, over the project's.
        const std::string fast = str(base / "fast.ghc");
        SCHECK(convertChartFile(str(base / "song.flp") + "#playlist", fast, "", 0, c.tempo[0].bpm * 2) == 0);
        Chart twice;
        SCHECK(loadChartFile(fast, "Normal", twice, err) && twice.notes.size() == c.notes.size() && !twice.tempo.empty() &&
               std::fabs(twice.tempo[0].bpm - c.tempo[0].bpm * 2) < 1e-9);
        bool halved = twice.notes.size() == c.notes.size();
        for (size_t i = 0; halved && i < c.notes.size(); ++i) halved = std::fabs(twice.notes[i].time - c.notes[i].time / 2) < 1e-6;
        SCHECK(halved);
        SCHECK(convertChartFile(str(base / "song.ghc"), str(base / "x.ghc"), "", 0, 200) != 0);  // a tempo for FL Studio songs only
    }
    // FL Studio's steps per beat: at 16, a beat is 4 PPQs, so the same ticks
    // come 4 times sooner (issue #36's song: 6:40 of notes, not 26:40).
    {
        FlpProject p16;
        SCHECK(readFlp(makeFl26Song(true, false, 16), p16, err) && p16.stepsPerBeat == 16 && p16.ticksPerBeat() == 384);
        put(base / "spb16.flp", makeFl26Song(true, false, 16));
        Chart q;
        FlpSongStats qs;
        SCHECK(flpSongToChart(str(base / "spb16.flp"), q, err, {}, &qs) && qs.stepsPerBeat == 16 && q.notes.size() == 9 &&
               q.playerNotes == Count(8));
        if (q.notes.size() == 9) SCHECK(std::fabs(q.notes.back().time - 800) < 1e-6 && std::fabs(q.notes[3].length - 175) < 1e-3);
        SCHECK(q.sections.size() == 1);  // 4 beats of 384 ticks hold the whole song
        // The pattern reader (SNIFF's one-pattern charts) times them the same way.
        Chart pat;
        SCHECK(flpToChart(p16, 1, pat, err) && !pat.notes.empty() && std::fabs(pat.notes.back().time - 200) < 1e-6);
    }
    // A playlist of audio clips alone plays no notes: no pattern is played for
    // it - by the pattern reader too (it has a playlist, of no pattern clips).
    put(base / "audio.flp", makeFl26Song(true, true));
    Chart none;
    SCHECK(!flpSongToChart(str(base / "audio.flp"), none, err) && err == "the playlist plays no notes");
    {
        FlpProject ap;
        SCHECK(readFlp(makeFl26Song(true, true), ap, err) && ap.hasPlaylist && ap.playlist.empty() && ap.arranged() &&
               flpSongNotes(ap, -1).empty());
        FlpProject lp;
        SCHECK(readFlp(makeFl26Song(false), lp, err) && !lp.arranged() && flpSongNotes(lp, -1).size() == 9);
    }
    // No playlist: a channel left out changes the chart, never where the
    // patterns play (pattern 2 stays at 768 ticks though pattern 1's notes
    // past its first bar are all the channel's).
    {
        put(base / "two.flp", makeFlpTwoPatterns());
        for (bool off : {false, true}) {
            FlpSongOptions o;
            if (off) o.offChannels = {1};
            Chart t;
            SCHECK(flpSongToChart(str(base / "two.flp"), t, err, o) && t.notes.size() == (off ? 2u : 3u) && !t.notes.empty() &&
                   std::fabs(t.notes.back().time - 3200) < 1e-6 && t.notes.back().side == 1 && t.notes.back().lane == 1);
        }
    }
    // Cut short anywhere - in a note event, a name, the playlist - it is
    // refused, never converted in part.
    {
        const std::string whole = makeFl26Song(true);
        bool refused = true;
        for (size_t at = 0; at < whole.size() && refused; ++at) {
            put(base / "cut.flp", whole.substr(0, at));
            Chart part;
            refused = !flpSongToChart(str(base / "cut.flp"), part, err);
        }
        SCHECK(refused);
    }
    // A project on standard input ("-", as a decompressor gives one too big
    // to unpack): the same chart. Its data's length is only known modulo 4 GiB
    // (FL Studio keeps it in 32 bits), so the stream must end where it agrees -
    // a stream cut short is refused all the same.
    {
        std::string file;
        int pat = 0;
        SCHECK(flpChartPath("-#playlist", file, pat) && file == "-" && pat == kFlpWholeSong);
        SCHECK(std::freopen(str(base / "song.flp").c_str(), "rb", stdin) != nullptr);
        Chart piped;
        FlpSongStats ps;
        std::vector<double> seen;
        SCHECK(flpSongToChart("-", piped, err, {}, &ps, [&](double v) { seen.push_back(v); }) && ps.notes == Count(11) &&
               piped.notes.size() == 9 && piped.playerNotes == Count(8) && piped.title == "Twenty Six");
        SCHECK(!seen.empty() && seen.back() == 1.0);
        const std::string whole = makeFl26Song(true);
        for (size_t cutAt : {whole.size() - 1, whole.size() - 3, whole.size() / 2}) {
            put(base / "cut.flp", whole.substr(0, cutAt));
            SCHECK(std::freopen(str(base / "cut.flp").c_str(), "rb", stdin) != nullptr);
            Chart part;
            SCHECK(!flpSongToChart("-", part, err) && err == "an FL Studio project cut short");
        }
        // More data than the length says, read from a file: what follows the
        // data is not read as events (a length short by a multiple of 4 GiB
        // would have to match the file's size).
        put(base / "tail.flp", whole + std::string("\xE0\x18", 2) + std::string(24, '\x01'));
        Chart tail;
        SCHECK(flpSongToChart(str(base / "tail.flp"), tail, err) && tail.playerNotes == Count(8) && tail.opponentNotes == Count(3));
    }
    // Spam: runs of one record (millions of one note at one tick) are counted
    // as they go - whatever order the runs come in, every note counts.
    {
        std::string ev;
        auto le = [](uint32_t v, int n) {
            std::string r;
            for (int i = 0; i < n; ++i) r += char((v >> (8 * i)) & 255);
            return r;
        };
        auto note = [&](uint32_t t, uint8_t pitch, uint16_t ch) {
            std::string r(24, '\0');
            r.replace(0, 4, le(t, 4));
            r.replace(6, 2, le(ch, 2));
            r.replace(8, 4, le(1, 4));
            r[12] = char(pitch);
            r[21] = char(100);
            return r;
        };
        std::string recs;
        for (int k = 0; k < 5000; ++k) recs += note(0, 48, 0);  // a run of 5,000
        recs += note(0, 49, 0) + note(0, 49, 0);                // another of 2
        for (int k = 0; k < 3; ++k) recs += note(0, 48, 0);     // the first again
        recs += note(96, 50, 1);                                // the opponent's
        // Two DirectWaves, then a mixer effect with names of its own (as FL
        // Studio 26 saves them, before the mixer event): not a channel's name.
        auto text = [&](uint8_t id, const std::string& t) {
            std::string w;
            for (char ch : t) { w += ch; w += char(0); }
            w += std::string(2, '\0');
            ev += char(id);
            ev += char(w.size());
            ev += w;
        };
        for (int ch = 0; ch < 2; ++ch) {
            ev += char(0x40) + le(uint32_t(ch), 2);
            text(0xC9, "DirectWave");
            text(0xCB, ch ? "DirectWave #2" : "DirectWave");
        }
        text(0xC9, "Fruity Parametric EQ 2");
        text(0xCB, "Fruity Parametric EQ 2");
        ev += char(0x41) + le(1, 2);
        ev += char(0xE0);
        size_t n = recs.size();
        do {
            uint8_t c = uint8_t(n & 0x7F);
            n >>= 7;
            if (n) c |= 0x80;
            ev += char(c);
        } while (n);
        ev += recs;
        std::string f = "FLhd" + le(6, 4) + std::string("\0\0\x04\0", 4) + char(96) + char(0) + "FLdt" + le(uint32_t(ev.size()), 4) + ev;
        put(base / "spam.flp", f);
        Chart spam;
        FlpSongStats ss;
        SCHECK(flpSongToChart(str(base / "spam.flp"), spam, err, {}, &ss) && ss.noteRecords == 5006 && ss.notes == Count(5006) &&
               spam.playerNotes == Count(5005) && spam.opponentNotes == Count(1) && spam.notes.size() == 3);
        bool counted = spam.notes.size() == 3;
        for (const Note& k : spam.notes)
            counted = counted && spam.countOf(k) == Count(k.lane == 0 ? 5003 : k.lane == 1 ? 2 : 1);
        SCHECK(counted);
        SCHECK(ss.channels.size() == 2 && ss.channels[0] == "0 DirectWave - player" && ss.channels[1] == "1 DirectWave #2 - opponent");
        // The same clip stacked on two of the playlist's tracks plays its
        // notes twice; another clip of it, once more: every note counts.
        std::string clips;
        for (auto [pos, track] : {std::pair<uint32_t, uint16_t>{0, 1}, {0, 2}, {384, 1}}) {
            std::string c(88, '\0');
            c.replace(0, 4, le(pos, 4));
            c.replace(4, 2, le(20480, 2));
            c.replace(6, 2, le(20481, 2));  // pattern 1
            c.replace(8, 4, le(384, 4));
            c.replace(12, 2, le(track, 2));
            c.replace(24, 4, le(0xFFFFFFFFu, 4));  // from the pattern's start
            c.replace(28, 4, le(0xFFFFFFFFu, 4));
            clips += c;
        }
        std::string ev2 = ev;
        ev2 += char(0xE9);
        ev2 += char(clips.size() & 0x7F | 0x80);
        ev2 += char(clips.size() >> 7);
        ev2 += clips;
        put(base / "stacked.flp", "FLhd" + le(6, 4) + std::string("\0\0\x04\0", 4) + char(96) + char(0) + "FLdt" +
                                      le(uint32_t(ev2.size()), 4) + ev2);
        Chart stacked;
        FlpSongStats ks;
        SCHECK(flpSongToChart(str(base / "stacked.flp"), stacked, err, {}, &ks) && ks.clips == 3 && ks.playlistClips == 3 &&
               ks.notes == Count(5006 * 3) && stacked.playerNotes == Count(5005 * 3) && stacked.opponentNotes == Count(3) &&
               stacked.notes.size() == 6);
        bool twice = false;
        for (const Note& k : stacked.notes)
            if (k.time == 0 && k.lane == 0) twice = stacked.countOf(k) == Count(5003 * 2);
        SCHECK(twice);
    }
    // Not a project, a project cut short, a project with no notes.
    Chart bad;
    put(base / "bad.flp", "not a project");
    SCHECK(!flpSongToChart(str(base / "bad.flp"), bad, err) && !err.empty());
    put(base / "short.flp", makeFl26Song(true).substr(0, 10));
    SCHECK(!flpSongToChart(str(base / "short.flp"), bad, err));
    SCHECK(!flpSongToChart(str(base / "missing.flp"), bad, err));
    fs::remove_all(base);
}

void testFlStudio() {
    FlpProject p;
    std::string err;
    SCHECK(readFlp(makeFlp(), p, err));
    SCHECK(p.ppqn == 96 && std::fabs(p.bpm - 150) < 1e-9 && p.title == "Forge Test" && p.chartChannel == 0);
    SCHECK(p.patterns.size() == 3 && p.patterns[0].name == "hard" && p.patterns[1].name == "easy");
    SCHECK(flpChartPatterns(p, true) == std::vector<int>({1, 2}));         // the melody is no chart
    SCHECK(flpChartPatterns(p, false) == std::vector<int>({1, 2, 3}));
    SCHECK(flpPatternLabel(p, 1) == "Hard" && flpPatternLabel(p, 3) == "Pattern 3");

    Chart c;
    SCHECK(flpToChart(p, 1, c, err));
    SCHECK(c.keys == 4 && c.notes.size() == 5 && c.playerNotes == 3 && c.opponentNotes == 2);
    if (c.notes.size() == 5) {
        // 96 ticks per beat at 150 BPM: 400 ms a beat.
        SCHECK(c.notes[0].side == 0 && c.notes[0].lane == 0 && std::fabs(c.notes[0].time) < 1e-6 && c.notes[0].length == 0);
        SCHECK(c.notes[1].side == 0 && c.notes[1].lane == 1 && std::fabs(c.notes[1].time - 400) < 1e-6);
        SCHECK(c.notes[2].side == 1 && c.notes[2].lane == 0 && std::fabs(c.notes[2].time - 1600) < 1e-6 &&
               std::fabs(c.notes[2].length - 300) < 1e-6);  // (96 - 24) ticks
        SCHECK(c.notes[3].side == 1 && c.notes[3].lane == 3 && std::fabs(c.notes[3].length - 100) < 1e-6);  // soft: (48 - 24) ticks
        SCHECK(c.notes[4].side == 1 && c.notes[4].lane == 1 && (c.notes[4].flags & kFlagAlt) && std::fabs(c.notes[4].time - 3200) < 1e-6);
    }
    SCHECK(c.sections.size() == 3 && !c.sections[0].mustHit && c.sections[1].mustHit && c.sections[2].mustHit);
    SCHECK(c.focusAt(100) == 0 && c.focusAt(2000) == 1);
    SCHECK(std::fabs(c.bpmAt(0) - 150) < 1e-9 && c.title == "Forge Test");

    // Several FL Studio files at once (issue #36: a chart split over 13
    // projects): one chart, in their names' order, overlaid or one after another.
    {
        const fs::path dir = fs::temp_directory_path() / "gh_flp_parts";
        fs::remove_all(dir);
        fs::create_directories(dir);
        for (const char* n : {"part-1.flp", "part-2.flp", "part-10.fsc"}) put(dir / n, makeFlp());
        const std::vector<std::string> files = {str(dir / "part-10.fsc"), str(dir / "part-1.flp"), str(dir / "part-2.flp")};
        Chart all;
        bool appended = true;
        SCHECK(flpFilesToChart(files, "hard", 0, 0, all, err, &appended) && !appended);  // the same song three times: overlaid
        SCHECK(all.notes.size() == 5 && all.playerNotes == Count(9) && all.opponentNotes == Count(6));  // the same notes stack
        SCHECK(!all.notes.empty() && std::fabs(all.notes.back().time - 3200) < 1e-6 && std::fabs(all.bpmAt(0) - 150) < 1e-9);
        SCHECK(flpFilesToChart(files, "hard", 0, 2, all, err, &appended) && appended);  // one after another: 4.8 s each
        SCHECK(all.notes.size() == 15 && !all.notes.empty() && std::fabs(all.notes.back().time - (3200 + 2 * 4800)) < 1e-6);
        SCHECK(all.sections.size() >= 9 && !all.sections[0].mustHit && all.sections[1].mustHit);
        SCHECK(!flpFilesToChart({str(dir / "missing.flp")}, "", 0, 0, all, err) && !err.empty());
        fs::remove_all(dir);
    }

    // MIDI, SNIFF's own input (and what FL Studio Mobile's .flm songs export):
    // the same lanes, holds and tempo as a pattern.
    {
        auto vlq = [](std::string& o, uint32_t v) {
            char tmp[5];
            int k = 0;
            tmp[k++] = char(v & 0x7F);
            while (v >>= 7) tmp[k++] = char(0x80 | (v & 0x7F));
            while (k) o += tmp[--k];
        };
        std::string trk;
        vlq(trk, 0); trk += "\xFF\x51\x03"; trk += char(0x06); trk += char(0x1A); trk += char(0x80);  // 400,000 us: 150 BPM
        vlq(trk, 0); trk += "\x90"; trk += char(48); trk += char(100);   // C3: the player's left
        vlq(trk, 24); trk += char(48); trk += char(0);                   // running status, velocity 0: off
        vlq(trk, 72); trk += "\x90"; trk += char(60); trk += char(100);   // C4 at a beat: the opponent's left
        vlq(trk, 24); trk += "\x80"; trk += char(60); trk += char(64);
        vlq(trk, 72); trk += "\x90"; trk += char(51); trk += char(100);   // D#3 at two beats, a beat long: a hold
        vlq(trk, 96); trk += "\x80"; trk += char(51); trk += char(64);
        vlq(trk, 0); trk += "\xFF\x2F"; trk += char(0);
        std::string mid = std::string("MThd\0\0\0\x06\0\x01\0\x01\0", 13) + char(96);
        mid += "MTrk";
        for (int sh = 24; sh >= 0; sh -= 8) mid += char((trk.size() >> sh) & 0xFF);
        mid += trk;
        FlpProject mp;
        SCHECK(readMidi(mid, mp, err) && mp.ppqn == 96 && std::fabs(mp.bpm - 150) < 1e-9 && mp.patterns.size() == 1 &&
               mp.patterns[0].notes.size() == 3);
        Chart mc;
        SCHECK(flpToChart(mp, 1, mc, err) && mc.notes.size() == 3);
        if (mc.notes.size() == 3) {
            SCHECK(mc.notes[0].side == 1 && mc.notes[0].lane == 0 && std::fabs(mc.notes[0].time) < 1e-6);
            SCHECK(mc.notes[1].side == 0 && mc.notes[1].lane == 0 && std::fabs(mc.notes[1].time - 400) < 1e-6);
            SCHECK(mc.notes[2].side == 1 && mc.notes[2].lane == 3 && std::fabs(mc.notes[2].time - 800) < 1e-6 &&
                   std::fabs(mc.notes[2].length - 300) < 1e-6);
        }
        FlpProject notMidi;
        SCHECK(!readMidi("MThd", notMidi, err));
        const fs::path md = fs::temp_directory_path() / "gh_midi";
        fs::remove_all(md);
        put(md / "song.mid", mid);
        FlpProject viaFile;
        std::string mfile;
        int mpat = 0;
        SCHECK(readFlpFile(str(md / "song.mid"), viaFile, err) && viaFile.patterns.size() == 1 &&
               flpChartPath(str(md / "song.mid"), mfile, mpat) && mpat == -1);
        fs::remove_all(md);
    }

    std::string file;
    int pat = 0;
    SCHECK(flpChartPath("a b/song.flp#2", file, pat) && file == "a b/song.flp" && pat == 2);
    SCHECK(flpChartPath("song.FSC", file, pat) && pat == -1);
    SCHECK(!flpChartPath("song.json", file, pat));

    // Through the chart loader and the song scan.
    const fs::path base = fs::temp_directory_path() / "gh_flp_scan";
    fs::remove_all(base);
    put(base / "mods" / "flpack" / "Forge Test.flp", makeFlp());
    Chart loaded;
    SCHECK(loadChartFile(str(base / "mods" / "flpack" / "Forge Test.flp") + "#2", "Easy", loaded, err) && loaded.notes.size() == 1);
    SongScan s;
    scanModsDir(str(base / "mods"), s);
    const SongEntry* e = byTitle(s, "Forge Test");
    SCHECK(e && e->diffs.size() == 2 && e->diffs[0] == "Easy (FL Studio)" && e->diffs[1] == "Hard (FL Studio)");
    fs::remove_all(base);
}

}  // namespace

// gh_tests --flp a.flp ...: what an FL Studio file holds, as SNIFF sees it.
int printFlp(int argc, char** argv, int first) {
    for (int i = first; i < argc; ++i) {
        FlpProject p;
        std::string err;
        if (!readFlpFile(argv[i], p, err)) {
            std::printf("%s: %s\n", argv[i], err.c_str());
            continue;
        }
        std::printf("%s: ppqn %d, bpm %.3f, title '%s', chart channel %d, %zu patterns\n", argv[i], p.ppqn, p.bpm,
                    p.title.c_str(), p.chartChannel, p.patterns.size());
        for (const FlpPattern& pat : p.patterns) {
            size_t chart = 0, onChannel = 0;
            for (const FlpNote& n : pat.notes) {
                onChannel += n.channel == p.chartChannel;
                chart += n.channel == p.chartChannel && ((n.pitch >= 48 && n.pitch <= 51) || (n.pitch >= 60 && n.pitch <= 63));
            }
            std::printf("  pattern %d '%s': %zu notes, %zu on the chart channel, %zu in the chart lanes\n", pat.number,
                        pat.name.c_str(), pat.notes.size(), onChannel, chart);
        }
        Chart c;
        if (flpToChart(p, -1, c, err)) std::printf("  chart: %zu notes, %.1f s\n", c.notes.size(), c.lengthMs / 1000.0);
        else std::printf("  no chart: %s\n", err.c_str());
    }
    return 0;
}

// Strict GHX discovery: never auto-convert legacy count files. Prefer
// an existing legacy chart for its own stem (its counts may differ from
// a neighbouring GHX); otherwise an explicit GHX takes precedence over JSON.
void testBinaryChartsInMods() {
    const auto base=fs::temp_directory_path()/"gh_scan_ghc";
    fs::remove_all(base);
    const auto mod=base/"mods"/"ghcpack";
    for(const char* key:{"alone","paired","old","thrsong","both"})
        put(mod/"songs"/key/"Inst.ogg","x");
    put(base/"alone.json",legacyChart("Alone",8));
    put(mod/"data"/"paired"/"paired.json",legacyChart("Paired",8));
    put(mod/"data"/"paired"/"paired-hard.json",legacyChart("Paired",12));
    put(base/"old.json",legacyChart("Old",8));
    put(base/"old-hard.json",legacyChart("Old",12));
    fs::create_directories(mod/"data"/"alone");
    fs::create_directories(mod/"data"/"old");
    std::string err;
#ifdef GH_ENABLE_GHX
    SCHECK(convertChartFile(str(base/"alone.json"),str(mod/"data"/"alone"/"alone.ghx"))==0);
    SCHECK(convertChartFile(str(mod/"data"/"paired"/"paired.json"),str(mod/"data"/"paired"/"paired.ghx"))==0);
#else
    put(mod/"data"/"alone"/"alone.json",legacyChart("Alone",8));
    SCHECK(convertChartFile(str(base/"alone.json"),str(mod/"data"/"alone"/"alone.ghx"))!=0);
#endif
    const auto old=mod/"data"/"old"/"old.ghc";
    SCHECK(convertChartToBinary(str(base/"old.json"),str(old),err));
    SCHECK(convertChartToBigit(str(base/"old.json"),str(mod/"data"/"old"/"old.ghb"),err));
    Chart hard;
    SCHECK(loadChartFile(str(base/"old-hard.json"),"Hard",hard,err)&&writeGhn(str(mod/"data"/"old"/"old-hard.ghn"),hard,err));
    fs::create_directories(mod/"data"/"thrsong");fs::create_directories(mod/"data"/"both");
    SCHECK(writeThrChart(str(mod/"data"/"thrsong"/"thrsong.thr"),hard,err)&&writeThrChart(str(mod/"data"/"both"/"both.thr"),hard,err));
    put(mod/"data"/"both"/"both.json",legacyChart("Both",8));
    auto find=[](const SongScan& s,const char* key)->const SongEntry*{
        for(const auto& e:s.songs)if(e.songKey==key)return &e;return nullptr;
    };
    const auto oldBytes=fileSize(str(old));
    for(int pass=0;pass<2;++pass){
        SongScan scan;scanModsDir(str(base/"mods"),scan);
        auto alone=find(scan,"alone"),paired=find(scan,"paired"),legacy=find(scan,"old");
        auto thr=find(scan,"thrsong"),both=find(scan,"both");
        SCHECK(alone&&!alone->autoChart&&alone->diffs.size()==1);
        SCHECK(paired&&paired->diffs.size()==2);
#ifdef GH_ENABLE_GHX
        SCHECK(alone&&!alone->chartPaths.empty()&&endsWithI(alone->chartPaths[0],".ghx"));
        SCHECK(paired&&paired->chartPaths.size()==2&&endsWithI(paired->chartPaths[0],".ghx")&&endsWithI(paired->chartPaths[1],"-hard.json"));
#endif
        SCHECK(thr&&thr->diffs.size()==1&&endsWithI(thr->chartPaths[0],".thr"));
        SCHECK(both&&both->diffs.size()==2);
        SCHECK(legacy&&legacy->diffs.size()==2&&endsWithI(legacy->chartPaths[0],"old.ghc")&&endsWithI(legacy->chartPaths[1],"old-hard.ghn"));
        SCHECK(!fs::exists(mod/"data"/"old"/"old.ghx")&&!fs::exists(mod/"data"/"old"/"old-hard.ghx"));
        SCHECK(fileSize(str(old))==oldBytes&&oldBytes>0);
        if(legacy&&legacy->chartPaths.size()==2){
            Chart a,b,ja,jb;
            SCHECK(loadChartFile(legacy->chartPaths[0],"Normal",a,err)&&loadChartFile(str(base/"old.json"),"Normal",ja,err)&&a.playerNotes==ja.playerNotes&&a.opponentNotes==ja.opponentNotes);
            SCHECK(loadChartFile(legacy->chartPaths[1],"Hard",b,err)&&loadChartFile(str(base/"old-hard.json"),"Hard",jb,err)&&b.playerNotes==jb.playerNotes&&b.opponentNotes==jb.opponentNotes);
        }
    }
    fs::remove_all(base);
}

// A legacy grouped chart stays playable in its own format; scanning must
// never create an archive from its counters or replace it with a smaller
// same-stem archive. No expansion is attempted, even for small counts.
void testOldChartsPastGhx(){
    const auto base=fs::temp_directory_path()/"gh_scan_pastghx";
    fs::remove_all(base);
    const auto mod=base/"mods"/"sniffpack";
    put(mod/"songs"/"spam"/"Inst.ogg","x");
    fs::create_directories(mod/"data"/"spam");
    std::string err;
    MaxNotesSpec spec;spec.title="Spam";spec.fromMs=1000;spec.toMs=1009.5;spec.bpm=150;
    spec.total=Count(3560023825730ull);
    Chart chart;
    const auto old=mod/"data"/"spam"/"spam-GHN.ghn",ghx=mod/"data"/"spam"/"spam-GHN.ghx";
    SCHECK(makeMaxNotesChart(spec,chart,err)&&chart.notes.size()==40&&chart.playerNotes==spec.total);
    SCHECK(writeGhn(str(old),chart,err));
    std::string made;
    SCHECK(!convertLegacyToGhx(str(old),made,err,nullptr,true)&&!fs::exists(ghx));
#ifdef GH_ENABLE_GHX
    // A neighbouring independent explicit chart is not evidence that the
    // legacy counters have become individual records.
    put(base/"small.json",legacyChart("Small",8));
    SCHECK(convertChartFile(str(base/"small.json"),str(ghx))==0);
#endif
    for(int pass=0;pass<2;++pass){
        SongScan scan;scanModsDir(str(base/"mods"),scan);
        const SongEntry* e=nullptr;
        for(const auto& song:scan.songs)if(song.songKey=="spam")e=&song;
        SCHECK(e&&e->diffs.size()==1&&endsWithI(e->chartPaths[0],".ghn"));
        if(e&&!e->chartPaths.empty()){
            Chart got;
            SCHECK(loadChartFile(e->chartPaths[0],"GHN",got,err)&&got.playerNotes==spec.total&&got.notes.size()==40);
        }
    }
#ifdef GH_ENABLE_GHX
    SCHECK(fs::exists(ghx)); // scanner leaves both physical files intact
#else
    SCHECK(!fs::exists(ghx));
#endif
    fs::remove_all(base);
}

// The iutk engine's charts (FNC1, issue #36), written here as its
// ChartBinary.hx reads them: version 2 (one note each), 3 (cells with 64-bit
// counts) and 4 (run-length varint streams with CRC-32s).
namespace iutk {
std::string le32(uint32_t v) { return std::string{char(v), char(v >> 8), char(v >> 16), char(v >> 24)}; }
std::string varint(uint64_t v) {
    std::string o;
    do {
        const unsigned char b = v & 0x7F;
        v >>= 7;
        o += char(v ? (b | 0x80) : b);
    } while (v);
    return o;
}
// A stream of run-length items: runs of equal values as repeats, the rest literal.
std::string runs(const std::vector<uint64_t>& vals, bool bytes) {
    std::string o;
    auto val = [&](uint64_t v) { o += bytes ? std::string(1, char(v)) : varint(v); };
    size_t i = 0;
    while (i < vals.size()) {
        size_t j = i + 1;
        while (j < vals.size() && vals[j] == vals[i]) ++j;
        if (j - i >= 2) {
            o += varint(((j - i - 2) << 1) | 1);  // one value, (n >> 1) + 2 times
            val(vals[i]);
            i = j;
            continue;
        }
        size_t k = i + 1;  // literal values up to the next repeat
        while (k < vals.size() && !(k + 1 < vals.size() && vals[k + 1] == vals[k])) ++k;
        o += varint((k - i - 1) << 1);  // (n >> 1) + 1 values
        for (size_t m = i; m < k; ++m) val(vals[m]);
        i = k;
    }
    return o;
}
struct Cell {
    int32_t time;
    int lane;
    uint64_t count;
};
std::string v4(const std::vector<Cell>& cells, uint64_t declared) {
    std::vector<uint64_t> d, m, c;
    size_t groups = 0;
    uint64_t prevT = 0, firstT = 0;
    for (size_t i = 0; i < cells.size();) {
        const uint64_t t = uint64_t(int64_t(cells[i].time) + 2147483648LL);
        if (groups == 0) firstT = t;
        else d.push_back(t - prevT - 1);
        prevT = t;
        unsigned mask = 0;
        size_t j = i;
        for (; j < cells.size() && cells[j].time == cells[i].time; ++j) {
            mask |= 1u << cells[j].lane;
            c.push_back(cells[j].count - 1);
        }
        m.push_back(mask);
        ++groups;
        i = j;
    }
    const std::string sd = runs(d, false), sm = runs(m, true), sc = runs(c, false);
    auto crc = [](const std::string& x) {
        return uint32_t(mz_crc32(MZ_CRC32_INIT, reinterpret_cast<const unsigned char*>(x.data()), x.size()));
    };
    return std::string("FNC1") + char(4) + varint(cells.size()) + varint(groups) + varint(declared) + varint(firstT) +
           varint(sd.size()) + varint(sm.size()) + varint(sc.size()) + le32(crc(sd)) + le32(crc(sm)) + le32(crc(sc)) + sd + sm + sc;
}
}  // namespace iutk

void testIutkCharts() {
    const fs::path base = fs::temp_directory_path() / "gh_iutk";
    fs::remove_all(base);
    fs::create_directories(base);
    std::string err;
    // Version 2: one note each; the same time and lane twice is one note of two.
    {
        std::string f = "FNC1";
        f += char(2);
        f += iutk::le32(4);
        for (int32_t t : {500, 500, 750, 1000}) f += iutk::le32(uint32_t(t));
        f += std::string{char(4), char(4), char(1), char(7)};
        put(base / "v2.bin", f);
        Chart c;
        SCHECK(isCountChart(str(base / "v2.bin")) && loadChartFile(str(base / "v2.bin"), "Normal", c, err));
        SCHECK(c.notes.size() == 3 && c.playerNotes == Count(3) && c.opponentNotes == Count(1) && c.rawNoteCount == Count(4));
        SCHECK(c.notes.size() == 3 && c.notes[0].time == 500 && c.notes[0].side == 1 && c.notes[0].lane == 0 &&
               c.countOf(c.notes[0]) == Count(2));
        SCHECK(c.notes.size() == 3 && c.notes[1].side == 0 && c.notes[1].lane == 1 && c.notes[2].lane == 3 && c.keys == 4 &&
               c.bpmAt(0) == 120);
        // Each note listed: the game stacks them, no compressed spam (issue #51).
        SCHECK(!c.compressedSpam && wrModeRefusal(c) == WrRefusal::kWrPlayable);
#ifdef GH_ENABLE_GHX
        // The physical importer sees both identical records before grouping.
        SCHECK(convertChartFile(str(base / "v2.bin"), str(base / "v2.ghx")) == 0);
        std::string skeleton;
        StreamedNotes raw;
        SCHECK(readGhxChart(str(base / "v2.ghx"), skeleton, raw, err) && raw.rawCount == 4 && raw.notes.size() == 4);
        if (raw.notes.size()==4) {
            SCHECK(raw.notes[0].time==500 && raw.notes[1].time==500 &&
                   raw.notes[0].noteData()==4 && raw.notes[1].noteData()==4 &&
                   raw.notes[2].noteData()==1 && raw.notes[3].noteData()==7 && raw.notes[3].time==1000);
            for (const auto& n : raw.notes) SCHECK(n.stack==1);
        }
        SCHECK(convertChartFile(str(base / "v2.bin"), str(base / "v2.ghx")) != 0);
        put(base / "tail.bin", f + "x");
        SCHECK(!convertChart(str(base / "tail.bin"),str(base / "tail.ghx"),err) && !fs::exists(base / "tail.ghx"));
        // A zero balanced by a two has a plausible total, but neither cell is a note.
        const auto mixed = std::string("FNC1\3",5) + iutk::le32(2) + std::string("\2",1) +
                           std::string(7+8+2+8,'\0') + std::string("\2",1) + std::string(7,'\0');
        put(base / "mixed.bin", mixed);
        SCHECK(!convertChart(str(base / "mixed.bin"),str(base / "mixed.ghx"),err) && !fs::exists(base / "mixed.ghx"));
#else
        SCHECK(convertChartFile(str(base / "v2.bin"), str(base / "v2.ghx")) != 0 && !fs::exists(base / "v2.ghx"));
#endif
        SCHECK(convertChartFile(str(base / "v2.bin"), str(base / "v2.ghc")) == 0);
        Chart g;
        SCHECK(loadChartFile(str(base / "v2.ghc"), "Normal", g, err) && g.notes.size() == 3 && g.playerNotes == Count(3) &&
               g.opponentNotes == Count(1) && g.countOf(g.notes[0]) == Count(2) && !g.compressedSpam);
    }
    // Exercise the post-threshold writer directly with a small FNC1
    // fixture. Only the second cell is counted, and it fits in a byte.
    {
        Chart cells;
        cells.keys = 4;
        for (unsigned i = 0; i < 2; ++i) {
            Note n;
            n.side = 1;
            n.lane = 0;
            n.time = i * 250;
            cells.setCount(n, Count(i ? 255u : 1u));
            cells.notes.push_back(n);
        }
        cells.finalize(120);
        const auto bin = str(base / "byte-counts.bin"), ghc = str(base / "byte-counts.ghc");
        Chart input, replay;
        std::string json;
        StreamedNotes sn, stored;
        SCHECK(writeFnc1(bin, cells, err) && loadChartFile(bin, "Normal", input, err));
        SCHECK(input.compressedSpam && chartAsStreamed(input, json, sn, err) && sn.big.empty());
        SCHECK(!writeBinaryChart(ghc, json, sn, 3, err) && !fs::exists(ghc));
        SCHECK(writeBinaryChart(ghc, json, sn, 3, err, true) && sn.big.empty());
        SCHECK(readBinaryChart(ghc, json, stored, err) && stored.compressedSpam &&
               stored.big.size() == 1 && stored.big[0].first == 1 && stored.notes.size() == 2 &&
               stored.countAt(0) == Count(1) && stored.countAt(1) == Count(255));
        SCHECK(loadChartFile(ghc, "Normal", replay, err) && replay.playerNotes == Count(256) &&
               replay.compressedSpam && wrModeRefusal(replay) == WrRefusal::kCompressedSpam);
        replay.countEachOnce();
        SCHECK(replay.playerNotes == Count(2));
    }
    // Version 3 (what iutk's converter writes), through the game's writer:
    // 64-bit counts, a stack of ten billion notes among them.
    Chart src;
    src.keys = 4;
    auto addNote = [&](double t, int lane, int side, uint64_t count) {
        Note n;
        n.time = t;
        n.lane = uint16_t(lane);
        n.side = uint8_t(side);
        src.notes.push_back(n);
        src.setCount(src.notes.back(), Count(count));
    };
    addNote(0, 0, 0, 1);
    addNote(0, 2, 1, 10000000000ull);
    addNote(250, 3, 1, 7);
    addNote(-40, 1, 0, 3);  // before the song starts: times are signed
    src.finalize(120);
    SCHECK(writeFnc1(str(base / "Chart.bin"), src, err));
    Chart v3;
    SCHECK(loadChartFile(str(base / "Chart.bin"), "Normal", v3, err));
    SCHECK(v3.notes.size() == 4 && v3.playerNotes == Count(10000000007ull) && v3.opponentNotes == Count(4));
    SCHECK(v3.notes.size() == 4 && v3.notes[0].time == -40 && v3.countOf(v3.notes[2]) == Count(10000000000ull) &&
           v3.notes[2].lane == 2);
    // Its counts are compressed spam (issue #51): a note worth ten billion.
    // .ghx and .thr list every note: a .thr does not take it, a .ghx (a
    // billion at most) takes each stack once; its counts stay an iutk .bin's.
    // WR mode (and Note multipliers OFF, issues #58 and #68) plays it with
    // each of its notes counted once.
    SCHECK(v3.compressedSpam && wrModeRefusal(v3) == WrRefusal::kCompressedSpam);
    {
        Chart once = v3;
        once.countEachOnce();
        SCHECK(once.notes.size() == 4 && once.playerNotes == Count(2) && once.opponentNotes == Count(2) &&
               once.countOf(once.notes[2]) == Count(1) && once.bigCounts.empty() && once.notes[2].lane == 2);
    }
    for (const char* ext : {".ghn", ".ghb", ".thr"}) {
        const fs::path out = base / (std::string("spam") + ext);
        SCHECK(convertChartFile(str(base / "Chart.bin"), str(out)) != 0 && !fs::exists(out));
    }
    // A source cell carrying a multiplier cannot become individual GHX notes.
    {
        ChartConvertInfo ci;
        Chart back;
        SCHECK(!convertChart(str(base / "Chart.bin"), str(base / "spam.ghx"), err, &ci) &&
               !fs::exists(base / "spam.ghx") && !fs::exists(base / "spam.ghc"));
        Chart asked;
        SCHECK(convertChartFile(str(base / "Chart.bin"), str(base / "spam3.ghc")) == 0 &&
               loadChartFile(str(base / "spam3.ghc"), "Normal", asked, err) && asked.playerNotes == v3.playerNotes && asked.compressedSpam);
        asked.countEachOnce();
        SCHECK(asked.playerNotes == Count(2) && asked.opponentNotes == Count(2));
    }
    SCHECK(!writeGhn(str(base / "spam2.ghn"), v3, err) && err.find("compressed spam") != std::string::npos &&
           !fs::exists(base / "spam2.ghn"));
    {
        SCHECK(!writeChartAsGhc(str(base / "spam2.ghc"), v3, err) && err.find("compressed spam") != std::string::npos);
        SCHECK(!writeChartAsGhb(str(base / "spam2.ghb"), v3, err) && err.find("compressed spam") != std::string::npos);
        SCHECK(!writeThrChart(str(base / "spam2.thr"), v3, err) && err.find("compressed spam") != std::string::npos);
        SCHECK(!fs::exists(base / "spam2.ghc") && !fs::exists(base / "spam2.ghb") && !fs::exists(base / "spam2.thr"));
    }
    SCHECK(convertChartFile(str(base / "Chart.bin"), str(base / "again.bin")) == 0);
    // The chart editor's preview keeps it compressed spam: a .ghn 2, read as
    // such (never a .ghn 3 that WR mode would take).
    {
        Chart pv;
        SCHECK(writeGhnPreview(str(base / "preview.ghn"), v3, err) && loadChartFile(str(base / "preview.ghn"), "Normal", pv, err) &&
               pv.compressedSpam && pv.playerNotes == v3.playerNotes && wrModeRefusal(pv) == WrRefusal::kCompressedSpam);
        Chart back;  // past a billion notes: every one listed all the same (issue #124)
        ChartConvertInfo ci;
        SCHECK(!convertChart(str(base / "preview.ghn"), str(base / "pv.ghx"), err, &ci) && !fs::exists(base / "pv.ghx"));
    }
    Chart again;
    SCHECK(loadChartFile(str(base / "again.bin"), "Normal", again, err) && again.playerNotes == v3.playerNotes && again.compressedSpam);
    // Counts of one only: notes listed, which every format takes.
    {
        Chart ones = src;
        for (Note& n : ones.notes) ones.setCount(n, Count(1));
        ones.finalize(120);
        SCHECK(writeFnc1(str(base / "ones.bin"), ones, err));
        Chart o;
        SCHECK(loadChartFile(str(base / "ones.bin"), "Normal", o, err) && !o.compressedSpam && o.playerNotes == Count(2));
#ifdef GH_ENABLE_GHX
        SCHECK(convertChartFile(str(base / "ones.bin"), str(base / "ones.ghx")) == 0);
#else
        SCHECK(convertChartFile(str(base / "ones.bin"), str(base / "ones.ghx")) != 0 && !fs::exists(base / "ones.ghx"));
#endif
        SCHECK(convertChartFile(str(base / "ones.bin"), str(base / "ones.thr")) == 0);
    }
    // A total that does not add up is refused.
    {
        std::ifstream in(base / "Chart.bin", std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        bytes[9] = char(bytes[9] + 1);  // the total's low byte
        put(base / "bad3.bin", bytes);
        Chart bad;
        SCHECK(!loadChartFile(str(base / "bad3.bin"), "Normal", bad, err) && err.find("notes") != std::string::npos);
    }
    // Version 4: streams with runs (repeats in M and C), times far apart, a
    // count near 2^64.
    const std::vector<iutk::Cell> cells = {{-100, 1, 1}, {0, 4, 1}, {0, 5, 1}, {0, 7, 2}, {1000, 4, 1}, {1000, 5, 1},
                                           {2000, 6, 18446744073709551000ull}, {2001, 0, 5}};
    uint64_t total = 0;
    for (const auto& cl : cells) total += cl.count;
    put(base / "v4.bin", iutk::v4(cells, total));
#ifdef GH_ENABLE_GHX
    {
        SCHECK(!convertChart(str(base / "v4.bin"),str(base / "many.ghx"),err) && !fs::exists(base / "many.ghx"));
        auto unit = iutk::v4({{-100,1,1},{0,4,1},{0,5,1},{10,4,1},{10,5,1}},5);
        put(base / "unit4.bin",unit);
        ChartConvertInfo info;
        SCHECK(convertChart(str(base / "unit4.bin"),str(base / "unit4.ghx"),err,&info) && info.notes==Count(5));
        unit.back() ^= 1;
        put(base / "corrupt4.bin",unit);
        SCHECK(!convertChart(str(base / "corrupt4.bin"),str(base / "corrupt4.ghx"),err) && !fs::exists(base / "corrupt4.ghx"));
    }
#endif
    Chart c4;
    SCHECK(loadChartFile(str(base / "v4.bin"), "Normal", c4, err));
    SCHECK(c4.notes.size() == cells.size() && c4.rawNoteCount == Count(total));
    if (c4.notes.size() == cells.size()) {
        SCHECK(c4.notes[0].time == -100 && c4.notes[0].side == 0 && c4.notes[0].lane == 1);
        SCHECK(c4.countOf(c4.notes[6]) == Count(18446744073709551000ull) && c4.notes[6].side == 1 && c4.notes[6].lane == 2);
        SCHECK(c4.notes[7].time == 2001 && c4.countOf(c4.notes[7]) == Count(5));
    }
    // A damaged stream fails its CRC-32.
    {
        std::string f = iutk::v4(cells, total);
        f[f.size() - 1] = char(f[f.size() - 1] ^ 0x01);
        put(base / "bad4.bin", f);
        Chart bad;
        SCHECK(!loadChartFile(str(base / "bad4.bin"), "Normal", bad, err));
    }
    // In a mod: iutk's Chart.bin beside the song's audio is the song's chart.
    const fs::path mod = base / "mods" / "iutkpack";
    put(mod / "songs" / "spam" / "Inst.ogg", "x");
    fs::create_directories(mod / "data" / "spam");
    fs::copy_file(base / "v4.bin", mod / "data" / "spam" / "Chart.bin");
    SongScan s;
    scanModsDir(str(base / "mods"), s);
    const SongEntry* spam = nullptr;
    for (const SongEntry& e : s.songs)
        if (e.songKey == "spam") spam = &e;
    SCHECK(spam && !spam->autoChart && spam->diffs.size() == 1 && spam->diffs[0] == "Normal" &&
           endsWithI(spam->chartPaths[0], "Chart.bin"));
    fs::remove_all(base);
}

// R-Slice's .raid (issue #36), written here op by op as its files are laid
// out: a literal run, a pattern repeated with its lanes moved, a burst and a
// clipped group, in a deflated version-2 chunk, beside a deflated meta.
namespace raidw {
struct Buf {
    std::string b;
    void u8(uint32_t v) { b += char(v); }
    void u32(uint32_t v) { b += iutk::le32(v); }
    void u64(uint64_t v) {
        u32(uint32_t(v));
        u32(uint32_t(v >> 32));
    }
    void var(uint64_t v) { b += iutk::varint(v); }
    void zig(int64_t v) { var((uint64_t(v) << 1) ^ uint64_t(v >> 63)); }
};
struct Ev {
    int64_t us;
    uint32_t lenUs;
    int lane, side, kind, type, stack;
};
// op 0 (absolute) or op 1 (inside a pattern, times and lanes from its origin)
void literal(Buf& o, const std::vector<Ev>& e, bool relative) {
    o.u8(relative ? 1 : 0);
    o.u32(uint32_t(e.size()));
    if (relative) o.var(uint64_t(e[0].us));
    else o.zig(e[0].us);
    for (size_t k = 1; k < e.size(); ++k) o.var(uint64_t(e[k].us - e[k - 1].us));
    for (const Ev& x : e) o.var(x.lenUs);
    for (size_t k = 0; k < e.size(); ++k) o.zig(relative ? 0 : 0);  // pitch (+1 when absolute: -1 + 1 = 0)
    for (const Ev& x : e) relative ? o.zig(x.lane) : o.var(uint64_t(x.lane));
    for (const Ev& x : e) o.var(uint64_t(x.side) | uint64_t(x.kind) << 1);
    for (const Ev& x : e) o.var(uint64_t(x.type));
    for (const Ev& x : e) o.var(uint64_t(x.stack));
}
std::string deflated(const std::string& raw) {
    mz_ulong n = mz_compressBound(mz_ulong(raw.size()));
    std::string out(n, '\0');
    mz_compress2(reinterpret_cast<unsigned char*>(out.data()), &n, reinterpret_cast<const unsigned char*>(raw.data()), mz_ulong(raw.size()), 6);
    out.resize(n);
    return out;
}
uint32_t crc(const std::string& s) { return uint32_t(mz_crc32(MZ_CRC32_INIT, reinterpret_cast<const unsigned char*>(s.data()), s.size())); }
}  // namespace raidw

void testRaidCharts() {
    using namespace raidw;
    const fs::path base = fs::temp_directory_path() / "gh_raid";
    fs::remove_all(base);
    fs::create_directories(base);
    std::string err;
    // Pattern 0: two notes half a second apart, a second long.
    Buf pat;
    pat.u32(1);
    literal(pat, {{0, 0, 0, 1, 0, 0, 1}, {500000, 0, 1, 1, 0, 0, 1}}, true);
    Buf pats;
    pats.u32(1);
    pats.u64(1000000);
    pats.u8(0);
    pats.u32(uint32_t(pat.b.size()));
    pats.b += pat.b;
    pats.u32(crc(pats.b));
    // The chunk: 3 notes, the pattern 3 times one lane right, a burst of 2 a
    // quarter second apart, and a group clipped to 8.0-9.6 s (4 of 8 notes).
    Buf ch;
    ch.u32(4);
    literal(ch, {{0, 0, 0, 1, 0, 0, 1}, {100000, 250000, 2, 0, 0, 0, 5}, {200000, 0, 3, 1, 1, 1, 1}}, false);
    ch.u8(2), ch.u32(0), ch.u32(3), ch.zig(1000000), ch.zig(0), ch.zig(1);
    ch.u8(4), ch.u32(0), ch.u32(2), ch.zig(5000000), ch.zig(0), ch.zig(0), ch.zig(250000);
    ch.u8(3), ch.u32(1), ch.u32(0), ch.u32(4), ch.zig(8000000), ch.zig(0), ch.zig(0), ch.zig(8000000), ch.zig(9600000);
    ch.u64(17);
    const std::string meta =
        "{\"raid\":1,\"title\":\"Raided\",\"keys\":4,\"speed\":2.5,\"noteTypes\":[\"\",\"Hurt Note\"],\"tempo\":[{\"timeMs\":0,\"bpm\":150,\"beat\":0}]}";
    std::string metaPayload = meta + iutk::le32(crc(meta));
    const std::string metaStored = deflated(metaPayload), chunkStored = deflated(ch.b);
    const uint64_t indexOff = 128, metaOff = indexOff + 56, patOff = metaOff + metaStored.size(), chunkOff = patOff + pats.b.size();
    Buf h;
    h.b = "RAID";
    h.u32(2), h.u32(0), h.u32(0), h.u32(0);
    h.u64(17), h.u64(1), h.u64(1), h.u64(indexOff), h.u64(56);
    h.u64(metaOff), h.u64(metaStored.size()), h.u64(metaPayload.size());
    h.u64(patOff), h.u64(0), h.u64(pats.b.size());
    h.u32(0), h.u32(0);
    h.b.resize(128, '\0');
    const uint32_t hc = crc(h.b);
    for (int i = 0; i < 4; ++i) h.b[size_t(108 + i)] = char(hc >> (8 * i));
    Buf idx;
    idx.u64(0), idx.u64(0), idx.u64(9500000), idx.u64(chunkOff);
    idx.u32(uint32_t(chunkStored.size())), idx.u32(uint32_t(ch.b.size())), idx.u32(17), idx.u32(4), idx.u32(crc(ch.b)), idx.u32(1);
    put(base / "song.raid", h.b + idx.b + metaStored + pats.b + chunkStored);
    Chart c;
    SCHECK(countChartKind(str(base / "song.raid")) == CountChartKind::Raid && loadChartFile(str(base / "song.raid"), "Hard", c, err));
    SCHECK(c.title == "Raided" && c.difficulty == "Hard" && c.keys == 4 && c.speed == 2.5 && c.bpmAt(0) == 150 && c.noteTypes.size() == 2);
    SCHECK(c.notes.size() == 17 && c.playerNotes + c.opponentNotes == Count(21));
    if (c.notes.size() == 17) {
        SCHECK(c.notes[1].time == 100 && c.notes[1].side == 0 && c.notes[1].lane == 2 && c.notes[1].length == 250.0f &&
               c.countOf(c.notes[1]) == Count(5));
        SCHECK(c.notes[2].time == 200 && c.notes[2].kind == kMine && c.notes[2].type == 1);
        SCHECK(c.notes[3].time == 1000 && c.notes[3].lane == 1 && c.notes[4].time == 1500 && c.notes[4].lane == 2);  // moved a lane
        SCHECK(c.notes[9].time == 5000 && c.notes[10].time == 5250 && c.notes[10].lane == 0);  // the burst
        SCHECK(c.notes[13].time == 8000 && c.notes[16].time == 9500);  // the group, clipped at 9.6 s
    }
    // A damaged chunk is refused.
    {
        std::string bytes = h.b + idx.b + metaStored + pats.b + chunkStored;
        bytes[bytes.size() - 3] = char(bytes[bytes.size() - 3] ^ 0x20);
        put(base / "bad.raid", bytes);
        Chart bad;
        SCHECK(!loadChartFile(str(base / "bad.raid"), "Hard", bad, err));
    }
    fs::remove_all(base);
}

// God's Hand's own count chart (.ghn, issue #36).
void testGhnCharts() {
    const fs::path base = fs::temp_directory_path() / "gh_ghn";
    fs::remove_all(base);
    fs::create_directories(base);
    std::string err;
    // Everything a chart holds, through a file and back.
    Chart c;
    c.title = "Counted \"song\"";
    c.difficulty = "Insane";
    c.opponent = "dad";
    c.player = "bf";
    c.gf = "gf";
    c.stage = "stage";
    c.keys = 1024;
    c.sideKeys[0] = 7;
    c.speed = 3.25;
    c.noteTypes = {"", "Hurt Note", "Alt Animation"};
    c.tempo = {{0, 128, 0}, {8000, 200, 0}};
    c.sections = {{0, true, false, false, 4, 128}, {1875, false, true, true, 4, 0}};
    c.focus = {{0, 1}, {1875, 0}};
    c.events = {{500, "Hey!", "BF", "0.6"}, {9000, "Change Scroll Speed", "1.5", ""}};
    Count huge;
    huge.w[3] = uint64_t(1) << 8;  // 2^200
    auto add = [&](double t, int lane, int side, float len, int kind, int type, uint8_t flags, const Count& k) {
        Note n;
        n.time = t;
        n.lane = uint16_t(lane);
        n.side = uint8_t(side);
        n.length = len;
        n.kind = uint8_t(kind);
        n.type = uint16_t(type);
        n.flags = flags;
        c.notes.push_back(n);
        c.setCount(c.notes.back(), k);
    };
    add(0.000001, 0, 1, 0, kNormal, 0, 0, Count(1));  // a nanosecond in
    add(250.5, 1023, 1, 1234.75f, kNormal, 2, kFlagAlt, Count(3));
    add(250.5, 6, 0, 0, kMine, 1, 0, Count(1));
    add(9999.999999, 3, 1, 0, kNormal, 0, 0, huge);
    add(12000, 2, 0, 500, kNormal, 0, kFlagGF, Count(5000000000ull));
    c.finalize(128);
    GhnStats st;
    SCHECK(writeGhn(str(base / "song.ghn"), c, err, &st) && st.notes == 5 && st.total == c.playerNotes + c.opponentNotes);
    Chart r;
    SCHECK(countChartKind(str(base / "song.ghn")) == CountChartKind::Ghn && loadChartFile(str(base / "song.ghn"), "Insane", r, err));
    SCHECK(r.title == c.title && r.opponent == "dad" && r.player == "bf" && r.gf == "gf" && r.stage == "stage" && r.keys == 1024 &&
           r.sideKeys[0] == 7 && r.speed == 3.25);
    SCHECK(r.noteTypes == c.noteTypes && r.tempo.size() == 2 && r.bpmAt(9000) == 200 && r.sections.size() == 2 && !r.sections[1].mustHit &&
           r.sections[1].gf && r.focus.size() == 2 && r.events.size() == 2 && r.events[0].name == "Hey!" && r.events[1].v1 == "1.5");
    SCHECK(r.notes.size() == c.notes.size() && r.playerNotes == c.playerNotes && r.opponentNotes == c.opponentNotes);
    for (size_t i = 0; i < std::min(r.notes.size(), c.notes.size()); ++i) {
        const Note& a = c.notes[i];
        const Note& b = r.notes[i];
        SCHECK(std::fabs(a.time - b.time) < 1e-9 && a.lane == b.lane && a.side == b.side && a.length == b.length && a.kind == b.kind &&
               a.type == b.type && (a.flags & ~kFlagBigCount) == (b.flags & ~kFlagBigCount) && c.countOf(a) == r.countOf(b));
    }
    SCHECK(r.playerNotes == huge + Count(4) && r.playerNotes.str() == "1606938044258990275541962092341162602522202993782792835301380");
    // A .ghn of 2.5.0 (version 3) lists every note: a note's count is that
    // many notes one after the other (issue #51) - but no .ghx lists this
    // many (a billion at most), so each of its notes stands for more than
    // itself: compressed spam (issue #118; WR mode counts each once).
    SCHECK(r.compressedSpam && wrModeRefusal(r) == WrRefusal::kCompressedSpam);
    {
        // The same file as a .ghn of before 2.5.0 (version 2, laid out the
        // same): its counts were a count chart's cells - compressed spam, which
        // WR mode and God's Hand's own formats turn away.
        std::ifstream in(base / "song.ghn", std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        SCHECK(bytes.size() > 128 && uint8_t(bytes[4]) == 3);
        bytes[4] = char(2);
        bytes.replace(60, 4, iutk::le32(raidw::crc(bytes.substr(0, 60))));
        put(base / "old.ghn", bytes);
        Chart old;
        SCHECK(loadChartFile(str(base / "old.ghn"), "Insane", old, err) && old.playerNotes == c.playerNotes && old.compressedSpam &&
               wrModeRefusal(old) == WrRefusal::kCompressedSpam);
        for (const char* ext : {".ghn", ".ghb", ".thr"}) {
            const fs::path out = base / (std::string("old-out") + ext);
            SCHECK(convertChartFile(str(base / "old.ghn"), str(out)) != 0 && !fs::exists(out));
        }
        // Past a billion notes, the .ghc keeps it as it is (issue #120).
        Chart kept;
        SCHECK(convertChartFile(str(base / "old.ghn"), str(base / "old-out.ghc")) == 0 &&
               loadChartFile(str(base / "old-out.ghc"), "Insane", kept, err) && kept.playerNotes == c.playerNotes && kept.compressedSpam);
    }
    // Damage is found: a block's checksum, a total that does not add up.
    {
        std::ifstream in(base / "song.ghn", std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::string b1 = bytes;
        b1[b1.size() - 2] = char(b1[b1.size() - 2] ^ 0x10);
        put(base / "bad1.ghn", b1);
        Chart bad;
        SCHECK(!loadChartFile(str(base / "bad1.ghn"), "Insane", bad, err));
    }
    // A spam chart repeats itself: stored once and repeated, it is a small file.
    Chart spam;
    spam.keys = 4;
    const int lanes[7] = {0, 1, 2, 3, 2, 1, 0};
    for (int i = 0; i < 7 * 140000; ++i) {
        Note n;
        n.time = 1000.0 + i * 1.5;  // 1.5 ms apart
        n.lane = uint16_t(lanes[i % 7]);
        n.side = 1;
        spam.notes.push_back(n);
    }
    spam.finalize(150);
    SCHECK(writeGhn(str(base / "spam.ghn"), spam, err, &st) && st.repeats >= 1 && st.blocks <= 2 && st.bytes < 300000);
    Chart sr;
    SCHECK(loadChartFile(str(base / "spam.ghn"), "Normal", sr, err) && sr.notes.size() == spam.notes.size() && sr.playerNotes == spam.playerNotes);
    bool same = sr.notes.size() == spam.notes.size();
    for (size_t i = 0; same && i < sr.notes.size(); i += 997) same = std::fabs(sr.notes[i].time - spam.notes[i].time) < 1e-6 && sr.notes[i].lane == spam.notes[i].lane;
    SCHECK(same);
    {
        // A .ghn of before 2.5.0 whose notes each count one: notes listed,
        // as ever.
        std::ifstream in(base / "spam.ghn", std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        bytes[4] = char(2);
        bytes.replace(60, 4, iutk::le32(raidw::crc(bytes.substr(0, 60))));
        put(base / "old-spam.ghn", bytes);
        Chart os;
        SCHECK(loadChartFile(str(base / "old-spam.ghn"), "Normal", os, err) && os.notes.size() == spam.notes.size() && !os.compressedSpam);
    }
    // A trillion notes a nanosecond apart, as one repeat: they load as a note
    // a millisecond (each counting a million), every one of them counted.
    {
        auto le32 = iutk::le32;
        std::string block{char(0), char(1), char(0), char(0), char(0), char(0)};  // one note: lane 0, the player's, count 1
        const std::string meta = "{\"ghn\":1,\"title\":\"Trillion\",\"keys\":4,\"playerNotes\":\"1000000000001\",\"opponentNotes\":\"0\",\"rawNotes\":\"1000000000001\"}";
        std::string dir;
        dir += char(0);
        dir += iutk::varint(1) + iutk::varint(block.size()) + iutk::varint(0) + le32(raidw::crc(block)) + iutk::varint(0) + iutk::varint(0);
        dir += char(1);
        dir += iutk::varint(0) + iutk::varint(1000000000000ull) + iutk::varint(2) + iutk::varint(0);  // shift 1 ns (zigzag 2), start 0
        std::string head = "GHN1" + le32(1) + le32(0) + le32(2);
        const uint64_t metaOff = 64, dirOff = metaOff + meta.size(), dataOff = dirOff + dir.size();
        head += le32(uint32_t(metaOff)) + le32(0) + le32(0) + le32(uint32_t(meta.size())) + le32(raidw::crc(meta));
        head += le32(uint32_t(dirOff)) + le32(0) + le32(uint32_t(dir.size())) + le32(raidw::crc(dir));
        head += le32(uint32_t(dataOff)) + le32(0);
        head += le32(raidw::crc(head));
        put(base / "trillion.ghn", head + meta + dir + block);
        Chart t;
        SCHECK(loadChartFile(str(base / "trillion.ghn"), "Normal", t, err));
        SCHECK(t.notes.size() == 1000000 && t.playerNotes == Count(1000000000001ull) && t.rawNoteCount == Count(1000000000001ull));
        SCHECK(t.notes.size() == 1000000 && t.countOf(t.notes[1]) == Count(1000000) && t.notes.back().time == 999999);
        // Repeated notes, each one listed (the game stacks them): every one
        // counted, as a .ghx lists them past a billion too (issue #124).
        SCHECK(!t.compressedSpam);
        // A total that does not match what the notes add up to is refused.
        std::string wrong = meta;
        wrong.replace(wrong.find("1000000000001"), 13, "1000000000002");
        std::string head2 = head.substr(0, 60);
        const std::string c2 = le32(raidw::crc(wrong));
        head2.replace(32, 4, c2);
        head2 += le32(raidw::crc(head2));
        put(base / "wrong.ghn", head2 + wrong + dir + block);
        Chart w;
        SCHECK(!loadChartFile(str(base / "wrong.ghn"), "Normal", w, err) && err.find("add up") != std::string::npos);
    }
    // Blocks A A A B B: a repeat that grows, then a new block and its repeat
    // (the directory and the blocks' first notes stay in step).
    {
        Chart ab;
        ab.title = "ab";
        const size_t kB = 65536;
        for (size_t b = 0; b < 5; ++b)
            for (size_t i = 0; i < kB; ++i) {
                Note n;
                n.time = double(b) * 100000.0 + double(i) * (b < 3 ? 1.0 : 1.5);
                n.lane = uint16_t(b < 3 ? 0 : 1);
                n.side = 1;
                ab.notes.push_back(n);
            }
        ab.finalize(120);
        GhnStats st2;
        SCHECK(writeGhn(str(base / "ab.ghn"), ab, err, &st2) && st2.blocks == 2 && st2.repeats == 2);
        Chart back;
        SCHECK(loadChartFile(str(base / "ab.ghn"), "Normal", back, err) && back.notes.size() == ab.notes.size());
        bool same = back.notes.size() == ab.notes.size();
        for (size_t i = 0; same && i < ab.notes.size(); ++i)
            same = std::fabs(back.notes[i].time - ab.notes[i].time) < 1e-6 && back.notes[i].lane == ab.notes[i].lane;
        SCHECK(same);
        // Saved again over itself (Windows does not rename over a file).
        SCHECK(writeGhn(str(base / "ab.ghn"), ab, err) && !fs::exists(base / "ab.ghn.part"));
    }
    // A count chart to .ghx: each counted note listed, the same chart played.
    {
        Chart small;
        small.keys = 4;
        small.title = "Small";
        small.events = {{100, "Hey!", "BF", "0.6"}};
        auto addS = [&](double t, int lane, int side, const Count& k) {
            Note n;
            n.time = t;
            n.lane = uint16_t(lane);
            n.side = uint8_t(side);
            small.notes.push_back(n);
            small.setCount(small.notes.back(), k);
        };
        addS(0, 0, 1, Count(3));
        addS(500, 2, 0, Count(1));
        addS(2500, 3, 1, Count(600));  // more than one stack of the reader's (255)
        small.finalize(120);
        SCHECK(writeGhn(str(base / "small.ghn"), small, err));
        SCHECK(convertChartFile(str(base / "small.ghn"), str(base / "small.ghx")) != 0 && !fs::exists(base / "small.ghx"));
        SCHECK(convertChartFile(str(base / "small.ghn"), str(base / "small.ghc")) == 0);
        Chart g;
        SCHECK(loadChartFile(str(base / "small.ghc"), "Normal", g, err) && g.playerNotes == Count(603) && g.opponentNotes == Count(1) &&
               g.events.size() == 1);
        bool sameNotes = g.notes.size() == small.notes.size();
        for (size_t i = 0; sameNotes && i < g.notes.size(); ++i)
            sameNotes = std::fabs(g.notes[i].time - small.notes[i].time) < 1e-6 && g.notes[i].lane == small.notes[i].lane &&
                        g.notes[i].side == small.notes[i].side && g.countOf(g.notes[i]) == small.countOf(small.notes[i]);
        SCHECK(sameNotes);
        // Sides with their own key counts (Leather): the opponent's as
        // keyCount and the player's as playerKeyCount, once each, through
        // .ghx and back (a second keyCount used to hide the opponent's).
        Chart lea = small;
        lea.keys = 6;
        lea.sideKeys[0] = 4;
        lea.sideKeys[1] = 6;
        lea.notes[2].lane = 5;  // a player note past the opponent's 4 keys
        SCHECK(writeGhn(str(base / "lea.ghn"), lea, err) && convertChartFile(str(base / "lea.ghn"), str(base / "lea.ghx")) != 0 && !fs::exists(base / "lea.ghx"));
        SCHECK(convertChartFile(str(base / "lea.ghn"), str(base / "lea.ghc")) == 0);
        Chart lg;
        SCHECK(loadChartFile(str(base / "lea.ghc"), "Normal", lg, err) && lg.sideKeys[0] == 4 && lg.sideKeys[1] == 6);
        if (lg.notes.size() == 3) SCHECK(lg.notes[2].side == 1 && lg.notes[2].lane == 5 && lg.notes[1].side == 0 && lg.notes[1].lane == 2);
        // The camera on the side with more keys, and on the one with fewer:
        // every lane of the other side comes back on that side (Leather
        // takes the values under the focused side's keys for that side).
        for (int focus = 0; focus < 2; ++focus) {
            Chart wide;
            wide.title = "Wide";
            wide.keys = 6;
            wide.sideKeys[0] = 4;
            wide.sideKeys[1] = 6;
            wide.focus = {{0, uint8_t(1 - focus)}};
            double t = 100;
            for (int side = 0; side < 2; ++side)
                for (int l = 0; l < wide.keysOf(side); ++l) {
                    Note n;
                    n.time = t;
                    t += 100;
                    n.side = uint8_t(side);
                    n.lane = uint16_t(l);
                    wide.notes.push_back(n);
                }
            wide.finalize(120);
            const std::string w = str(base / ("wide" + std::to_string(focus)));
#ifdef GH_ENABLE_GHX
            const std::string ext = ".ghx";
            SCHECK(writeChartAsGhx(w + ext, wide, err));
#else
            const std::string ext = ".ghc";
            SCHECK(writeChartAsGhc(w + ext, wide, err));
            SCHECK(!writeChartAsGhx(w + ".ghx", wide, err));
#endif
            Chart wg;
            SCHECK(loadChartFile(w + ext, "Normal", wg, err) && wg.notes.size() == wide.notes.size());
            bool same = wg.notes.size() == wide.notes.size();
            for (size_t i = 0; same && i < wg.notes.size(); ++i)
                same = wg.notes[i].side == wide.notes[i].side && wg.notes[i].lane == wide.notes[i].lane;
            SCHECK(same);
        }
        // Large counts stay in an explicitly requested count format.
        {
            Chart kept;
            SCHECK(convertChartFile(str(base / "song.ghn"), str(base / "huge.ghx")) != 0 &&
                   !fs::exists(base / "huge.ghx") && !fs::exists(base / "huge.ghc"));
            SCHECK(convertChartFile(str(base / "song.ghn"), str(base / "huge.ghc")) == 0 &&
                   loadChartFile(str(base / "huge.ghc"), "Normal", kept, err) && kept.notes.size() == c.notes.size() &&
                   kept.playerNotes == c.playerNotes && kept.opponentNotes == c.opponentNotes && kept.compressedSpam);
            fs::remove(base / "huge.ghc");
        }
        {
            std::string made;
            GhxWriteStats st;
            SCHECK(!convertLegacyToGhx(str(base / "song.ghn"), made, err, &st) && !fs::exists(base / "song.ghx"));
            SCHECK(!convertLegacyToGhx(str(base / "song.ghn"), made, err, &st, true) && !fs::exists(base / "song.ghx"));
            Chart old;
            SCHECK(loadChartFile(str(base / "song.ghn"), "Normal", old, err) && old.playerNotes == c.playerNotes &&
                   old.opponentNotes == c.opponentNotes && old.compressedSpam);
            old.countEachOnce();
            SCHECK(old.playerNotes + old.opponentNotes == Count(uint64_t(c.notes.size())));
        }
        // The old .ghc and .ghb of before 2.5.0 (.ghc 5, .ghb 3): count
        // charts' cells, compressed spam (issue #51): read as such, and past
        // a billion notes kept as a .ghc (issue #120) when made a .ghx.
        SCHECK(writeChartAsGhc(str(base / "huge.ghc"), c, err) && writeChartAsGhb(str(base / "huge.ghb"), c, err));
        const std::pair<const char*, int> olds[] = {{"huge.ghc", 5}, {"huge.ghb", 3}};
        for (const auto& [name, was] : olds) {
            std::ifstream in(base / name, std::ios::binary);
            std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            bytes[4] = char(was);
            const fs::path old = base / (std::string("old-") + name);
            put(old, bytes);
            Chart o;
            SCHECK(loadChartFile(str(old), "Normal", o, err) && o.playerNotes == c.playerNotes && o.compressedSpam);
            Chart kept;
            ChartConvertInfo ci;
            SCHECK(!convertChart(str(old), str(old) + ".ghx", err, &ci) && !fs::exists(str(old) + ".ghx"));
            const std::string dst=str(old)+".copy.ghc";
            SCHECK(convertChart(str(old),dst,err,&ci) && ci.written==dst && loadChartFile(dst,"Normal",kept,err) &&
                   kept.notes.size()==c.notes.size() && kept.playerNotes==c.playerNotes && kept.compressedSpam);
        }
        // An old .ghc of a few notes, small counts: its notes listed in the .ghx.
        {
            std::string made;
            GhxWriteStats st;
            SCHECK(writeChartAsGhc(str(base / "few.ghc"), small, err) && !convertLegacyToGhx(str(base / "few.ghc"), made, err, &st) &&
                   !fs::exists(base / "few.ghx"));
            Chart f;
            SCHECK(loadChartFile(str(base / "few.ghc"), "Normal", f, err) && f.playerNotes == Count(603) && f.opponentNotes == Count(1));
        }
    }
    // Extra keys off: a 7-key count chart plays with 4 keys, as its JSON would.
    {
        Chart k7;
        k7.keys = 7;
        auto add7 = [&](double t, int lane, const Count& k) {
            Note n;
            n.time = t;
            n.lane = uint16_t(lane);
            n.side = 1;
            k7.notes.push_back(n);
            k7.setCount(k7.notes.back(), k);
        };
        add7(0, 0, Count(2));
        add7(0, 4, Count(3));  // lane 4 -> 0: one stack of 5
        add7(100, 6, Count(1));
        k7.finalize(120);
        SCHECK(writeGhn(str(base / "k7.ghn"), k7, err));
        Chart on, off;
        SCHECK(loadChartFile(str(base / "k7.ghn"), "Normal", on, err, {}, 0, true) && on.keys == 7 && on.notes.size() == 3);
        SCHECK(loadChartFile(str(base / "k7.ghn"), "Normal", off, err, {}, 0, false) && off.keys == 4 && off.notes.size() == 2 &&
               off.countOf(off.notes[0]) == Count(5) && off.notes[1].lane == 2 && off.playerNotes == Count(6));
    }
    fs::remove_all(base);
}

// JS Engine's compressed JSON (issue #36): its "Save Compressed" writes the
// chart with no spaces or line breaks - all of it one line, millions of notes
// long. Read whole or streamed, it is the same chart as the indented one.
void testCompressedJson() {
    const fs::path base = fs::temp_directory_path() / "gh_compressed_json";
    fs::remove_all(base);
    fs::create_directories(base);
    std::string pretty = "{\n  \"song\": {\n    \"song\": \"Packed\",\n    \"bpm\": 150,\n    \"speed\": 2.5,\n    \"player1\": \"bf\",\n"
                         "    \"player2\": \"dad\",\n    \"events\": [[1000, [[\"Hey!\", \"BF\", \"0.6\"]]]],\n    \"notes\": [\n";
    const int sections = 400;
    for (int sct = 0; sct < sections; ++sct) {
        pretty += std::string(sct ? ",\n" : "") + "      {\"mustHitSection\": " + (sct % 2 ? "true" : "false") +
                  ", \"lengthInSteps\": 16, \"sectionNotes\": [";
        for (int k = 0; k < 64; ++k)
            pretty += std::string(k ? ", " : "") + "[" + std::to_string(sct * 1600 + k * 25) + ", " + std::to_string(k % 8) + ", " +
                      (k % 16 == 0 ? "100" : "0") + "]";
        pretty += "]}";
    }
    pretty += "\n    ]\n  }\n}\n";
    // As Haxe's Json.stringify(json) writes it: the same tokens, nothing between them.
    std::string packed;
    bool inStr = false;
    for (char ch : pretty) {
        if (ch == '"') inStr = !inStr;
        if (inStr || (ch != ' ' && ch != '\n')) packed += ch;
    }
    SCHECK(packed.find('\n') == std::string::npos && packed.size() < pretty.size());
    put(base / "packed.json", packed);
    put(base / "pretty.json", pretty);
    std::string err;
    Chart a, b, c;
    SCHECK(loadChartFile(str(base / "pretty.json"), "Normal", a, err));
    SCHECK(loadChartFile(str(base / "packed.json"), "Normal", b, err));
    SCHECK(loadChartFile(str(base / "packed.json"), "Normal", c, err, {}, 1));  // streamed
    SCHECK(a.notes.size() == size_t(sections) * 64 && a.title == "Packed" && a.events.size() == 1);
    bool same = b.notes.size() == a.notes.size() && c.notes.size() == a.notes.size() && b.playerNotes == a.playerNotes &&
                c.playerNotes == a.playerNotes && c.events.size() == 1 && std::fabs(c.speed - 2.5) < 1e-9;
    for (size_t i = 0; same && i < a.notes.size(); ++i)
        same = a.notes[i].time == c.notes[i].time && a.notes[i].lane == c.notes[i].lane && a.notes[i].side == c.notes[i].side &&
               a.notes[i].length == c.notes[i].length;
    SCHECK(same);
    fs::remove_all(base);
}

// The version a binary chart says it is (the u32 after its magic).
uint32_t fileVersion(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    unsigned char h[8] = {};
    f.read(reinterpret_cast<char*>(h), 8);
    return uint32_t(h[4]) | uint32_t(h[5]) << 8 | uint32_t(h[6]) << 16 | uint32_t(h[7]) << 24;
}

// Issue #36's max-notes charts: 2^65,536 - 1 notes unless told otherwise
// (the game's counts have no top), the player's alone, notes listed one after
// the other on each lane every millisecond - as a .ghx, a billion at most
// (issue #114: every note a record).
void testMaxNotesCharts() {
    const fs::path base = fs::temp_directory_path() / "gh_maxnotes";
    fs::remove_all(base);
    fs::create_directories(base);
    std::string err;
    MaxNotesSpec spec;
    spec.title = "Max";
    spec.fromMs = 1000.4;  // whole milliseconds: 1001 to 1010
    spec.toMs = 1010.9;
    spec.bpm = 150;
    Chart c;
    SCHECK(makeMaxNotesChart(spec, c, err));
    SCHECK(c.notes.size() == 40 && c.playerNotes == spec.total && spec.total == Count::allOnes(65536) && c.opponentNotes.isZero() &&
           c.keys == 4 && c.title == "Max" && !c.compressedSpam);
    SCHECK(c.playerNotes.bits() == 65536 && c.playerNotes.str().size() == 19729);
    // Equal shares, the first cell also counting what is left over (2^65,536 - 1 = 15 mod 40),
    // two counts in all, each kept once.
    Count share = spec.total;
    const uint32_t rem = share.divSmall(40);
    SCHECK(rem == 15 && c.countOf(c.notes.front()) == share + Count(15) && c.bigCounts.size() == 2);
    bool equal = true;
    for (size_t i = 1; i < c.notes.size(); ++i) equal = equal && c.countOf(c.notes[i]) == share;
    SCHECK(equal);
    SCHECK(std::fabs(c.notes.front().time - 1001) < 1e-9 && std::fabs(c.notes.back().time - 1010) < 1e-9 && c.notes.back().lane == 3);
    SCHECK(c.focusAt(5000) == 1 && !c.sections.empty() && c.sections[0].mustHit);
    // As a .ghx: every note a record, so not 2^65,536 - 1 of them - the
    // .ghc beside it keeps them (issue #120), as a .ghc asked for does; the
    // other old formats are not written. 1,015 of them, read back as the 40
    // stacks they are.
    for (const char* ext : {".ghn", ".ghb"}) {
        const std::string out = str(base / (std::string("max") + ext));
        SCHECK(makeMaxNotesChartFile(out, spec) != 0 && !fs::exists(out));
    }
    SCHECK(makeMaxNotesChartFile(str(base / "max.ghx"), spec) != 0 && !fs::exists(base / "max.ghx") && !fs::exists(base / "max.ghc"));
    SCHECK(makeMaxNotesChartFile(str(base / "max.ghc"), spec) == 0);
    {
        Chart back;
        SCHECK(loadChartFile(str(base / "max.ghc"), "Normal", back, err) && back.playerNotes == spec.total && back.notes.size() == 40 && back.compressedSpam);
        fs::remove(base / "max.ghc");
        MaxNotesSpec some=spec;some.total=Count(1015);
        SCHECK(makeMaxNotesChartFile(str(base / "some.ghx"), some) != 0 && !fs::exists(base / "some.ghx"));
        SCHECK(makeMaxNotesChartFile(str(base / "some.ghc"), some) == 0);
        Chart small;
        SCHECK(loadChartFile(str(base / "some.ghc"), "Normal", small, err) && small.playerNotes == Count(1015) && small.notes.size() == 40);
    }
    // The formats of 64-bit counts at most say so, and write nothing (a .thr
    // numbers its notes in 64-bit floating point: 2^53 at most).
    SCHECK(makeMaxNotesChartFile(str(base / "max.bin"), spec) != 0 && !fs::exists(base / "max.bin"));
    SCHECK(writeGhn(str(base / "max.ghn"), c, err));  // an old count chart (the old writer, kept for this)
    SCHECK(convertChartFile(str(base / "max.ghn"), str(base / "max2.bin")) != 0);
    SCHECK(convertChartFile(str(base / "max.ghn"), str(base / "max2.thr")) != 0 && !fs::exists(base / "max2.thr"));
    {
        SCHECK(convertChartFile(str(base / "max.ghn"), str(base / "max2.ghx")) != 0 &&
               !fs::exists(base / "max2.ghx") && !fs::exists(base / "max2.ghc"));
        SCHECK(convertChartFile(str(base / "max.ghn"), str(base / "max2.ghc")) == 0);
        Chart kept;
        SCHECK(loadChartFile(str(base / "max2.ghc"), "Normal", kept, err) && kept.notes.size() == 40 && kept.playerNotes == spec.total);
    }
    {
        std::string made;
        GhxWriteStats st;
        SCHECK(!convertLegacyToGhx(str(base / "max.ghn"), made, err, &st) && !fs::exists(base / "max.ghx"));
        SCHECK(!convertLegacyToGhx(str(base / "max.ghn"), made, err, &st, true) && !fs::exists(base / "max.ghx"));
        Chart old;
        SCHECK(loadChartFile(str(base / "max.ghn"), "Normal", old, err) && old.playerNotes == spec.total && old.compressedSpam);
        old.countEachOnce();
        SCHECK(old.playerNotes == Count(40));
    }
    // Any number at all in memory: 2^200,000 + 12,345 notes.
    {
        MaxNotesSpec more = spec;
        more.total = Count::allOnes(200000) + Count(12346);
        Chart m;
        SCHECK(makeMaxNotesChart(more, m, err) && m.playerNotes == more.total && m.playerNotes.bits() == 200001);
        // Fewer notes than cells: refused, not rounded up.
        more.total = Count(39);
        SCHECK(!makeMaxNotesChart(more, m, err) && !err.empty());
    }
    spec.toMs = 10;  // before it starts
    SCHECK(!makeMaxNotesChart(spec, c, err) && !err.empty());
    // A run past 2^65,536 - 1 in a .ghc's table is read as it is (there is no
    // top): 2^65,536 written over 2^65,536 - 1 (9,363 bytes each).
    {
        Chart one;
        Note n;
        n.time = 100;
        n.side = 1;
        one.notes.push_back(n);
        one.setCount(one.notes.back(), Count::allOnes(65536));
        one.finalize(120);
        SCHECK(writeChartAsGhc(str(base / "one.ghc"), one, err));
        // A run past a stack byte: .ghc 6 and .ghb 4.
        SCHECK(fileVersion(str(base / "one.ghc")) == 6 && writeChartAsGhb(str(base / "one.ghb"), one, err) &&
               fileVersion(str(base / "one.ghb")) == 4);
        std::ifstream in(base / "one.ghc", std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        // The table: u64 1 (notes), u64 9,364 (bytes: an index gap and the count), u64 packed, the packed bytes.
        const uint64_t tableLen = 9364;
        std::string key(16, '\0');
        key[0] = 1;
        std::memcpy(key.data() + 8, &tableLen, 8);
        const size_t at = bytes.find(key);
        SCHECK(at != std::string::npos && at + 24 <= bytes.size());
        if (at != std::string::npos && at + 24 <= bytes.size()) {
            uint64_t packed = 0;
            std::memcpy(&packed, bytes.data() + at + 16, 8);
            std::string raw(size_t(tableLen), '\0');
            mz_ulong rawLen = mz_ulong(tableLen);
            SCHECK(packed <= bytes.size() - at - 24 &&
                   mz_uncompress(reinterpret_cast<unsigned char*>(raw.data()), &rawLen,
                                 reinterpret_cast<const unsigned char*>(bytes.data() + at + 24), mz_ulong(packed)) == MZ_OK &&
                   rawLen == tableLen && uint8_t(raw[1]) == 0xFF && uint8_t(raw[9363]) == 0x03);
            for (size_t k = 1; k < 9363; ++k) raw[k] = char(0x80);
            raw[9363] = char(0x04);
            mz_ulong zLen = mz_compressBound(mz_ulong(tableLen));
            std::string z(size_t(zLen), '\0');
            SCHECK(mz_compress(reinterpret_cast<unsigned char*>(z.data()), &zLen, reinterpret_cast<const unsigned char*>(raw.data()),
                               mz_ulong(tableLen)) == MZ_OK);
            z.resize(size_t(zLen));
            const uint64_t zl = z.size();
            std::string patched = bytes.substr(0, at + 16);
            patched.append(reinterpret_cast<const char*>(&zl), 8);
            patched += z + bytes.substr(at + 24 + size_t(std::min<uint64_t>(packed, bytes.size() - at - 24)));
            put(base / "past.ghc", patched);
            Chart past;
            SCHECK(loadChartFile(str(base / "past.ghc"), "Normal", past, err) && past.playerNotes == Count::allOnes(65536) + Count(1) &&
                   past.compressedSpam);  // past what a .ghx lists (issue #118)
        }
    }
    fs::remove_all(base);
}

// Freeplay's icons (issue #36): the chart's "player2", that character's
// "healthicon", then images/icons/icon-<icon>.png or <icon>.png, in the
// song's own folders first and the shared ones after.
void testSongIcons() {
    const fs::path base = fs::temp_directory_path() / "gh_song_icons";
    fs::remove_all(base);
    const fs::path mod = base / "mymod", other = base / "othermod";
    put(mod / "data/duel/duel.json", R"({"song": {"song": "Duel", "player1": "bf", "player2": "rival", "bpm": 120, "notes": []}})");
    put(mod / "characters/rival.json", R"({"image": "characters/rival", "healthicon": "rival-face", "animations": []})");
    put(mod / "images/icons/icon-rival-face.png", "png");
    put(mod / "data/solo/solo.json", R"({"song": {"song": "Solo", "player2": "loner", "notes": []}})");
    put(other / "images/icons/loner.png", "png");  // another mod's, named without "icon-"
    put(mod / "data/none/none.json", R"({"song": {"song": "None", "player2": "nobody", "notes": []}})");
    SongEntry e;
    e.assetRoots = {str(mod)};
    e.chartPaths = {str(mod / "data/duel/duel.json")};
    SCHECK(endsWith(findSongIcon(e, {}), "icons/icon-rival-face.png"));
    e.chartPaths = {str(mod / "data/solo/solo.json")};
    SCHECK(findSongIcon(e, {}).empty());                           // not in its own folders...
    SCHECK(endsWith(findSongIcon(e, {str(other)}), "icons/loner.png"));  // ...but in another mod's
    e.chartPaths = {str(mod / "data/none/none.json")};
    SCHECK(findSongIcon(e, {str(other)}).empty());  // no icon anywhere: the game's own
    e.builtin = true;
    e.chartPaths = {str(mod / "data/duel/duel.json")};
    SCHECK(findSongIcon(e, {}).empty());  // built-in songs keep their own icons
    fs::remove_all(base);
}

// JSON merging (issue #36): split charts back into one.
namespace mergetest {
// A legacy Psych chart: `secs` sections of 4 beats at 120 BPM (2 s each),
// mustHitSection alternating from true; notes as [time, data, length].
std::string chart(const std::string& song, int secs, const std::vector<std::vector<std::string>>& notesBySection,
                  const std::string& events = "[]") {
    std::string o = "{\"song\":{\"song\":\"" + song + "\",\"bpm\":120,\"speed\":2.5,\"player1\":\"bf\",\"player2\":\"dad\",\"notes\":[";
    for (int i = 0; i < secs; ++i) {
        o += std::string(i ? "," : "") + "{\"sectionNotes\":[";
        if (size_t(i) < notesBySection.size())
            for (size_t k = 0; k < notesBySection[size_t(i)].size(); ++k) o += std::string(k ? "," : "") + notesBySection[size_t(i)][k];
        o += "],\"mustHitSection\":" + std::string(i % 2 == 0 ? "true" : "false") + ",\"sectionBeats\":4}";
    }
    return o + "],\"events\":" + events + "}}";
}
// What a chart plays: every note as (time, side, lane, count).
std::vector<std::tuple<double, int, int, uint64_t>> plays(const std::string& path) {
    Chart c;
    std::string err;
    std::vector<std::tuple<double, int, int, uint64_t>> v;
    if (!loadChartFile(path, "Normal", c, err)) return v;
    for (const Note& n : c.notes) v.emplace_back(n.time, n.side, n.lane, c.countOf(n).sat64());
    std::sort(v.begin(), v.end());
    return v;
}
}  // namespace mergetest

// AutoChart's charts: a .ghx marked "autochart" (an old .ghac is made one),
// read back marked, never written in another engine's format, and listed as
// their song's difficulties.
void testAutoChartFiles() {
    const fs::path base = fs::temp_directory_path() / "gh_ghac";
    fs::remove_all(base);
    fs::create_directories(base);
    std::string err;
    Chart c;
    c.autoCharted = true;
    c.title = "Loose";
    for (int i = 0; i < 16; ++i) {
        Note n;
        n.time = 500.0 + i * 250.0;
        n.lane = uint16_t(i % 4);
        n.side = uint8_t(i % 2);
        c.notes.push_back(n);
    }
    c.finalize(120);
    // A song of loose audio in songs/, with an AutoChart saved beside it.
    putWav(base / "songs" / "Loose.wav", 6);
    SCHECK(writeGhn(str(base / "songs" / "Loose-autochart-hard.ghac"), c, err));
    SCHECK(isAutoChartFile(str(base / "songs" / "Loose-autochart-hard.ghac")) && isCountChart(str(base / "songs" / "Loose-autochart-hard.ghac")));
    Chart back;
    SCHECK(loadChartFile(str(base / "songs" / "Loose-autochart-hard.ghac"), "Hard", back, err) && back.autoCharted && back.notes.size() == 16);
    // Never another engine's format.
    SCHECK(!writeFnc1(str(base / "x.bin"), back, err) && !fs::exists(base / "x.bin"));
    for (const char* ext : {".ghc", ".ghn", ".ghac", ".json", ".thr"}) {
        const fs::path out = base / (std::string("x") + ext);
        SCHECK(convertChartFile(str(base / "songs" / "Loose-autochart-hard.ghac"), str(out)) != 0 && !fs::exists(out));
    }
    // AutoChart data retains its provenance in GHAC and is not converted
    // into an apparently record-eligible GHX.
    SCHECK(convertChartFile(str(base / "songs" / "Loose-autochart-hard.ghac"), str(base / "y.ghx")) != 0 && !fs::exists(base / "y.ghx"));
    SCHECK(!writeChartAsGhx(str(base / "w.ghx"), back, err) && !fs::exists(base / "w.ghx"));
    // An independently authored explicit chart remains admissible.
#ifdef GH_ENABLE_GHX
    put(base/"real.json",legacyChart("Real",8));
    SCHECK(convertChartFile(str(base/"real.json"),str(base/"real.ghx"))==0);
    SCHECK(convertChartFile(str(base/"real.json"),str(base/"renamed.ghx"),"Changed")!=0 &&
           !fs::exists(base/"renamed.ghx"));
    SCHECK(convertChartFile(str(base/"real.ghx"),str(base/"shifted.ghx"),"",100)!=0 &&
           !fs::exists(base/"shifted.ghx"));
    Chart m;
    SCHECK(loadChartFile(str(base/"real.ghx"),"Normal",m,err)&&!m.autoCharted&&m.notes.size()==8);
#endif
    SongScan sc;
    scanSongsDir(str(base / "songs"), sc);
    const SongEntry* e = byTitle(sc, "Loose");
    SCHECK(e && e->autoChart && e->diffs.size() == 4 && e->diffs.back() == "AutoChart Hard" && endsWith(e->chartPaths.back(), ".ghac"));
    SCHECK(!fs::exists(base / "songs" / "Loose-autochart-hard.ghx") && fs::exists(base / "songs" / "Loose-autochart-hard.ghac"));
    if (e && !e->chartPaths.empty()) {
        Chart m;
        SCHECK(loadChartFile(e->chartPaths.back(), "AutoChart Hard", m, err) && m.autoCharted && m.notes.size() == 16);
    }
    // In a song's folder, a saved AutoChart is one of its charts.
    put(base / "songs" / "Folder" / "folder.json", R"({"song":{"song":"Folder","bpm":120,"notes":[{"sectionNotes":[[0,0,0]],"mustHitSection":true}]}})");
    putWav(base / "songs" / "Folder" / "Inst.wav", 4);
    SCHECK(writeGhn(str(base / "songs" / "Folder" / "folder-autochart-easy.ghac"), c, err));
    SongScan sc2;
    scanSongsDir(str(base / "songs"), sc2);
    const SongEntry* f = byTitle(sc2, "Folder");
    SCHECK(f && std::find(f->diffs.begin(), f->diffs.end(), "AutoChart Easy") != f->diffs.end());
    // SAVE for a loose file (SNIFF's, the chart editor's): its folder, its
    // audio there as Inst - the folder's song keeps the id, the loose file's
    // AutoChart is "~auto", so each opens as itself.
    auto byId = [](const SongScan& s, const std::string& id) -> const SongEntry* {
        const SongEntry* hit = nullptr;
        int n = 0;
        for (const SongEntry& x : s.songs)
            if (x.id == id) hit = &x, ++n;
        return n == 1 ? hit : nullptr;  // one song an id
    };
    fs::create_directories(base / "songs" / "Loose");
    put(base / "songs" / "Loose" / "loose-sniff-normal.json",
        R"({"song":{"song":"Loose","bpm":120,"notes":[{"sectionNotes":[[0,0,0]],"mustHitSection":true}]}})");
    SCHECK(keepSongAudio(str(base / "songs" / "Loose.wav"), str(base / "songs" / "Loose") + "/") &&
           fs::file_size(base / "songs" / "Loose" / "Inst.wav") == fs::file_size(base / "songs" / "Loose.wav"));
    SongScan sc3;
    scanSongsDir(str(base / "songs"), sc3);
    const SongEntry* saved = byId(sc3, "custom:songs/loose");
    const SongEntry* auto3 = byId(sc3, "custom:songs/loose~auto");
    SCHECK(saved && !saved->autoChart && endsWith(saved->inst, "Inst.wav") && saved->diffs.size() == 1 && saved->diffs[0] == "Sniff Normal");
    SCHECK(auto3 && auto3->autoChart && endsWith(auto3->inst, "Loose.wav") && auto3->diffs.back() == "AutoChart Hard");
    SCHECK(byId(sc3, "custom:songs/folder") != nullptr);  // no loose file of its name: its id as before
    // A folder of audio alone under another name: once a chart is saved in
    // it, the audio is still found (as Inst, a link to it or a copy).
    putWav(base / "songs" / "Tune" / "music.wav", 3);
    SongScan sc4;
    scanSongsDir(str(base / "songs"), sc4);
    const SongEntry* tune = byId(sc4, "custom:songs/tune");
    SCHECK(tune && tune->autoChart && endsWith(tune->inst, "music.wav"));
    put(base / "songs" / "Tune" / "tune-sniff-hard.json",
        R"({"song":{"song":"Tune","bpm":120,"notes":[{"sectionNotes":[[0,1,0]],"mustHitSection":true}]}})");
    SCHECK(tune && keepSongAudio(tune->inst, str(base / "songs" / "Tune") + "/") && fs::exists(base / "songs" / "Tune" / "Inst.wav"));
    SongScan sc5;
    scanSongsDir(str(base / "songs"), sc5);
    const SongEntry* tuned = byId(sc5, "custom:songs/tune");
    SCHECK(tuned && !tuned->autoChart && endsWith(tuned->inst, "Inst.wav") && tuned->diffs.size() == 1);
    // Audio already by a name the scan reads, where it is: nothing added.
    SCHECK(keepSongAudio(str(base / "songs" / "Folder" / "Inst.wav"), str(base / "songs" / "Folder") + "/"));
    size_t files = 0;
    for (const auto& de : fs::directory_iterator(base / "songs" / "Folder")) files += de.is_regular_file() ? 1 : 0;
    SCHECK(files == 3);  // folder.json, Inst.wav, folder-autochart-easy.ghac; no migration
    fs::remove_all(base);
}

// The threadripper engine's .thr, as strand reads it.
namespace thrw {
std::string le(uint64_t v, int n) {
    std::string r;
    for (int i = 0; i < n; ++i) r += char((v >> (8 * i)) & 255);
    return r;
}
std::string f64(double d) {
    uint64_t v;
    std::memcpy(&v, &d, 8);
    return le(v, 8);
}
std::string f32(float f) {
    uint32_t v;
    std::memcpy(&v, &f, 4);
    return le(v, 4);
}
// A Zstandard frame holding `data` as it is (one raw block).
std::string zstdRaw(const std::string& data) {
    std::string z = le(0xFD2FB528u, 4);
    z += char(0xA0);  // single segment, 4-byte content size
    z += le(data.size(), 4);
    z += le(1u | uint32_t(data.size()) << 3, 3);  // the last block, raw
    return z + data;
}
// A zip of the given entries, each stored with its method's bytes as given.
struct Entry {
    std::string name, data;
    uint16_t method;
    size_t size;  // uncompressed
    uint32_t crc;
};
std::string zip(const std::vector<Entry>& es) {
    std::string out, cd;
    for (const Entry& e : es) {
        const size_t at = out.size();
        out += le(0x04034b50u, 4) + le(20, 2) + le(0, 2) + le(e.method, 2) + le(0, 4) + le(e.crc, 4) + le(e.data.size(), 4) +
               le(e.size, 4) + le(e.name.size(), 2) + le(0, 2) + e.name + e.data;
        cd += le(0x02014b50u, 4) + le(20, 2) + le(20, 2) + le(0, 2) + le(e.method, 2) + le(0, 4) + le(e.crc, 4) + le(e.data.size(), 4) +
              le(e.size, 4) + le(e.name.size(), 2) + le(0, 2) + le(0, 2) + le(0, 2) + le(0, 2) + le(0, 4) + le(at, 4) + e.name;
    }
    const size_t cdAt = out.size();
    out += cd + le(0x06054b50u, 4) + le(0, 2) + le(0, 2) + le(es.size(), 2) + le(es.size(), 2) + le(cd.size(), 4) + le(cdAt, 4) + le(0, 2);
    return out;
}
Entry entry(const std::string& name, const std::string& data, uint16_t method) {
    const uint32_t crc = uint32_t(mz_crc32(MZ_CRC32_INIT, reinterpret_cast<const unsigned char*>(data.data()), data.size()));
    return {name, method == 93 ? zstdRaw(data) : data, method, data.size(), crc};
}
}  // namespace thrw

namespace lzmavec {
#include "lzma_vectors.inc"
}

// LZMA (issue #36: threadripper packs .thr charts with it when asked),
// checked against streams Python's lzma module wrote, and a .thr packed with
// it the way threadripper lays its files out now: numbered sections with
// Psych's fields in their flags, holds kept exactly apart, events apart, two
// charts in one bundle.
void testLzmaAndThreadripper() {
    auto lcg = [](size_t n, const char* alphabet) {
        std::string out;
        uint32_t x = 12345;
        for (size_t i = 0; i < n; ++i) {
            x = (x * 1103515245u + 12345u) & 0x7fffffffu;
            const unsigned v = (x >> 16) & 0xFF;
            out += alphabet ? alphabet[v % std::strlen(alphabet)] : char(v);
        }
        return out;
    };
    const std::string A = lcg(4000, "abcdefgh"), B = lcg(1000, nullptr);
    std::string C = std::string(30000, 'Z');
    for (int i = 0; i < 2000; ++i) C += "AB";
    for (int i = 0; i < 300; ++i) C += "God's Hand ";
    auto unpack = [](const std::string& packed, size_t n, std::string& out, std::string& err) {
        out.assign(n, '\0');
        return lzma::decodeAlone(reinterpret_cast<const uint8_t*>(packed.data()), packed.size(), reinterpret_cast<uint8_t*>(out.data()), n, err);
    };
    std::string out, err;
    SCHECK(unpack(lzmavec::kLzmaA, A.size(), out, err) && out == A);
    SCHECK(unpack(lzmavec::kLzmaB, B.size(), out, err) && out == B);   // literals
    SCHECK(unpack(lzmavec::kLzmaC, C.size(), out, err) && out == C);   // runs: matches over themselves
    SCHECK(unpack(lzmavec::kLzmaA2, A.size(), out, err) && out == A);  // lc 0, lp 2, pb 0
    SCHECK(unpack(lzmavec::kLzmaC2, C.size(), out, err) && out == C);  // lc 4, pb 4, a 4 KiB dictionary
    // Cut short or damaged: refused (never read past either end).
    SCHECK(!unpack(lzmavec::kLzmaA.substr(0, lzmavec::kLzmaA.size() / 2), A.size(), out, err));
    {
        bool safe = true;
        for (size_t at = 13; at < lzmavec::kLzmaA.size(); at += 37) {
            std::string bad = lzmavec::kLzmaA;
            bad[at] = char(bad[at] ^ 0x5A);
            std::string o, e;
            const bool ok = unpack(bad, A.size(), o, e);
            safe = safe && (ok || !e.empty()) && o.size() == A.size();
        }
        SCHECK(safe);
    }
    SCHECK(!unpack(std::string("\x5D\0\0\x01\0", 5), 10, out, err));

    const fs::path base = fs::temp_directory_path() / "gh_thr_lzma";
    fs::remove_all(base);
    put(base / "test.thr", lzmavec::kThrLzma);
    Chart c;
    SCHECK(isThrChart(str(base / "test.thr")) && loadThrChart(str(base / "test.thr"), c, err));
    // Five notes in the records and two in extras.bin (Haxe-serialized: a
    // note with five fields, and a Hurt Note).
    SCHECK(c.title == "Thr Test" && c.notes.size() == 7);
    auto noteAt = [&](double ms, int lane) -> const Note* {
        for (const Note& n : c.notes)
            if (std::fabs(n.time - ms) < 1e-6 && n.lane == lane) return &n;
        return nullptr;
    };
    {
        // Sides from noteData and each section's mustHitSection; the hold kept whole.
        const Note *a = noteAt(0, 0), *b = noteAt(500, 1), *d = noteAt(2000, 1), *e = noteAt(2250, 2), *g = noteAt(3000, 3);
        SCHECK(a && a->side == 1 && b && b->side == 0 && std::fabs(b->length - 123.456789) < 1e-3 && (b->flags & kFlagAlt));
        SCHECK(d && d->side == 0 && e && e->side == 1 && g && g->side == 1);
        const Note *hurt = noteAt(500, 3), *fifth = noteAt(3500.5, 2);
        SCHECK(hurt && hurt->kind == kMine && hurt->side == 0 && std::fabs(hurt->length - 250) < 1e-3);
        SCHECK(fifth && fifth->side == 1 && fifth->kind == kNormal && fifth->length == 0);
    }
    // The tempo as Psych works it out: 4 beats at 120, then changeBPM to 240.
    SCHECK(c.tempo.size() == 2 && std::fabs(c.tempo[1].timeMs - 2000) < 1e-6 && c.tempo[1].bpm == 240);
    SCHECK(c.sections.size() == 3 && c.sections[0].mustHit && !c.sections[1].mustHit && std::fabs(c.sections[2].timeMs - 3000) < 1e-6 &&
           c.sections[2].beats == 2);
    SCHECK(c.focusAt(100) == 1 && c.focusAt(2100) == 0 && c.focusAt(3100) == 1);
    SCHECK(c.events.size() == 1 && c.events[0].name == "Add Camera Zoom" && std::fabs(c.events[0].timeMs - 250) < 1e-9);
    // The bundle's second chart: its own song fields and events.
    Chart hard;
    SCHECK(loadChartFile(str(base / "test.thr") + "#2", "Hard", hard, err) && hard.title == "Thr Test Hard" && hard.notes.size() == 1 &&
           hard.opponentNotes == Count(1) && std::fabs(hard.speed - 3) < 1e-9);
    SCHECK(hard.events.size() == 1 && hard.events[0].name == "Hey!");
    Chart none;
    SCHECK(!loadThrChart(str(base / "test.thr") + "#3", none, err) && err.find("2 charts") != std::string::npos);
    // In a song's folder, each chart of the bundle is a difficulty of its own.
    {
        fs::create_directories(base / "songs" / "thr-test");
        put(base / "songs" / "thr-test" / "thr-test.thr", lzmavec::kThrLzma);
        put(base / "songs" / "thr-test" / "Inst.ogg", "not audio");
        SongScan sc;
        scanSongsDir(str(base / "songs"), sc);
        bool both = false;
        for (const SongEntry& e : sc.songs)
            if (e.diffs.size() == 2 && e.chartPaths.size() == 2) {
                const bool second = endsWithI(e.chartPaths[0], ".thr#2") || endsWithI(e.chartPaths[1], ".thr#2");
                both = second && (equalsI(e.diffs[0], "Hard") || equalsI(e.diffs[1], "Hard"));
            }
        SCHECK(both);
        SCHECK(thrPartNames(str(base / "test.thr")).size() == 2 && thrPartNames(str(base / "missing.thr")).empty());
    }
    // A .thr as God's Hand wrote it up to 2.3.0 (strand's layout): each
    // section starts with its time and keeps its BPM at +16 - still read so.
    {
        auto le = [](uint64_t v, int n) {
            std::string r;
            for (int i = 0; i < n; ++i) r += char((v >> (8 * i)) & 255);
            return r;
        };
        auto f64 = [&](double d) {
            uint64_t v;
            std::memcpy(&v, &d, 8);
            return le(v, 8);
        };
        std::string secs = le(0x534C4254u, 4) + std::string(4, '\0') + f64(2) + std::string(16, '\0');
        secs += f64(0) + le(1, 4) + le(1, 4) + f64(150) + f64(4) + le(0, 4) + le(0, 4);     // must, 150 BPM
        secs += f64(1600) + le(1, 4) + le(0, 4) + f64(180) + f64(4) + le(0, 4) + le(0, 4);  // the opponent's, 180 BPM
        std::string notes = le(0x4E4C4254u, 4) + std::string(4, '\0') + f64(2) + std::string(16, '\0');
        notes += f64(0) + std::string(4, '\0') + le(0, 2) + le(0, 2);
        notes += f64(1700) + std::string(4, '\0') + le(1, 2) + le(0, 2);
        const std::string meta = R"({"song":{"song":"Old","bpm":150,"format":"psych_v1"},"tbl":{"parts":[{"prefix":"","keyCount":4,)"
                                 R"("types":[null],"notesPerFile":4194304,"noteFiles":1,"noteCount":2}]}})";
        mz_zip_archive z{};
        const std::string old = str(base / "old.thr");
        SCHECK(mz_zip_writer_init_file(&z, old.c_str(), 0) &&
               mz_zip_writer_add_mem(&z, "notes/sections.bin", secs.data(), secs.size(), MZ_DEFAULT_LEVEL) &&
               mz_zip_writer_add_mem(&z, "notes/notes-00000.bin", notes.data(), notes.size(), MZ_DEFAULT_LEVEL) &&
               mz_zip_writer_add_mem(&z, "Old-metadata.json", meta.data(), meta.size(), MZ_DEFAULT_LEVEL) &&
               mz_zip_writer_finalize_archive(&z));
        mz_zip_writer_end(&z);
        Chart o;
        SCHECK(loadThrChart(old, o, err) && o.notes.size() == 2 && o.playerNotes == Count(2) && o.tempo.size() == 2 &&
               std::fabs(o.tempo[1].timeMs - 1600) < 1e-9 && o.tempo[1].bpm == 180 && o.sections.size() == 2 && o.focusAt(100) == 1 &&
               o.focusAt(1650) == 0);
        // One note a millisecond: each section starts at the running note
        // count too, yet its own clock (BPM and beats) says the earlier layout.
        std::string secs2 = le(0x534C4254u, 4) + std::string(4, '\0') + f64(2) + std::string(16, '\0');
        secs2 += f64(0) + le(2000, 4) + le(1, 4) + f64(120) + f64(4) + le(0, 4) + le(0, 4);     // 2000 ms at 120 BPM
        secs2 += f64(2000) + le(1000, 4) + le(0, 4) + f64(240) + f64(4) + le(0, 4) + le(0, 4);  // 1000 ms at 240 BPM
        std::string notes2 = le(0x4E4C4254u, 4) + std::string(4, '\0') + f64(3000) + std::string(16, '\0');
        for (int i = 0; i < 3000; ++i) notes2 += f64(i) + std::string(4, '\0') + le(uint64_t(i % 4), 2) + le(0, 2);
        const std::string meta2 = R"({"song":{"song":"Dense","bpm":120,"format":"psych_v1"},"tbl":{"parts":[{"prefix":"","keyCount":4,)"
                                  R"("types":[null],"notesPerFile":4194304,"noteFiles":1,"noteCount":3000}]}})";
        const std::string dense = str(base / "dense.thr");
        mz_zip_archive z2{};
        SCHECK(mz_zip_writer_init_file(&z2, dense.c_str(), 0) &&
               mz_zip_writer_add_mem(&z2, "notes/sections.bin", secs2.data(), secs2.size(), MZ_DEFAULT_LEVEL) &&
               mz_zip_writer_add_mem(&z2, "notes/notes-00000.bin", notes2.data(), notes2.size(), MZ_DEFAULT_LEVEL) &&
               mz_zip_writer_add_mem(&z2, "Dense-metadata.json", meta2.data(), meta2.size(), MZ_DEFAULT_LEVEL) &&
               mz_zip_writer_finalize_archive(&z2));
        mz_zip_writer_end(&z2);
        Chart d;
        SCHECK(loadThrChart(dense, d, err) && d.notes.size() == 3000 && d.tempo.size() == 2 && std::fabs(d.tempo[1].timeMs - 2000) < 1e-9 &&
               d.tempo[1].bpm == 240 && d.sections.size() == 2 && std::fabs(d.sections[1].timeMs - 2000) < 1e-9);
    }
    fs::remove_all(base);
}

// The PulseForge menu style (issue #36): its menu music is found in the
// player's PulseForge copy (assets/menu, LFS pointers left out), and its 8x8
// letters draw every character of the six languages' tables.
namespace pfletters {
#include "../src/font8x8.inc"
}
void testPulseForgeStyle() {
    const fs::path base = fs::temp_directory_path() / "gh_pulseforge";
    fs::remove_all(base);
    const fs::path game = base / "GodsHand", copy = base / "PulseForge-1.0.0-windows", menu = copy / "assets" / "menu";
    fs::create_directories(game);
    fs::create_directories(menu);
    put(menu / "b-track.mp3", std::string(4096, 'x'));
    put(menu / "a-track.ogg", std::string(4096, 'y'));
    put(menu / "README.md", "not a track");
    put(menu / "pointer.mp3", "version https://git-lfs.github.com/spec/v1\noid sha256:00\nsize 5\n");
    std::string where;
    std::vector<std::string> v = findPulseForgeTracks("", str(game) + "/", "", &where);
    SCHECK(v.size() == 2 && endsWith(v[0], "a-track.ogg") && endsWith(v[1], "b-track.mp3") && where == str(copy));
    // A folder chosen in Options wins; a phone's pulseforge/ folder is the last place looked.
    const fs::path chosen = base / "mine";
    fs::create_directories(chosen);
    put(chosen / "c.wav", std::string(4096, 'z'));
    v = findPulseForgeTracks(str(chosen), str(game) + "/", "", &where);
    SCHECK(v.size() == 1 && endsWith(v[0], "c.wav") && where == str(chosen));
    fs::remove_all(copy);
    const fs::path data = base / "data";
    fs::create_directories(data / "pulseforge");
    put(data / "pulseforge" / "d.ogg", std::string(4096, 'w'));
    v = findPulseForgeTracks("", str(game) + "/", str(data) + "/", &where);
    SCHECK(v.size() == 1 && endsWith(v[0], "d.ogg"));
    SCHECK(findPulseForgeTracks("", str(game) + "/", "", &where).empty() && where.empty());

    // Issue #64: with no copy, PulseForge's tracks come from its repository.
    // Only names that save as they are; GitHub's listing.
    SCHECK(forgeSafeName("Life Letters.mp3") && forgeSafeName("grants-opus.MP3") && forgeSafeName("a.ogg") && forgeSafeName("b.wav"));
    SCHECK(!forgeSafeName("") && !forgeSafeName("README.md") && !forgeSafeName("../evil.mp3") && !forgeSafeName("a/b.mp3") &&
           !forgeSafeName("a\\b.mp3") && !forgeSafeName("C:x.mp3") && !forgeSafeName(".hidden.mp3") && !forgeSafeName("x.mp3.") &&
           !forgeSafeName("new\nline.mp3") && !forgeSafeName("mp3"));
    SCHECK(forgeNamesFromListing(R"([{"name":"Life Letters.mp3","type":"file","size":132},{"name":"README.md","type":"file"},
        {"name":"sub","type":"dir"},{"name":"../x.mp3","type":"file"},{"name":"grants-opus.mp3","type":"file"},
        {"name":"Life Letters.mp3","type":"file"}])") == std::vector<std::string>({"Life Letters.mp3", "grants-opus.mp3"}));
    SCHECK(forgeNamesFromListing(R"({"message":"API rate limit exceeded"})").empty() && forgeNamesFromListing("not json").empty());
    {
        std::string sha;
        uint64_t size = 0;
        SCHECK(parseLfsPointer("version https://git-lfs.github.com/spec/v1\noid sha256:716639F64DB7D23068C64B7672F7DD88634AAFE5AA595916E75F5BE98DD96613\n"
                               "size 3554879\n", sha, size) &&
               sha == "716639f64db7d23068c64b7672f7dd88634aafe5aa595916e75f5be98dd96613" && size == 3554879);
        SCHECK(!parseLfsPointer("version https://git-lfs.github.com/spec/v1\noid sha256:00\nsize 5\n", sha, size));
        SCHECK(!parseLfsPointer("version x\noid sha256:716639f64db7d23068c64b7672f7dd88634aafe5aa595916e75f5be98dd96613\n", sha, size));
        SCHECK(!parseLfsPointer("ID3\x03\x00 an mp3", sha, size));
    }
    SCHECK(urlEscapeName("Life Letters.mp3") == "Life%20Letters.mp3" && urlEscapeName("a-b_c~d.ogg") == "a-b_c~d.ogg" &&
           urlEscapeName("caf\xC3\xA9#1.mp3") == "caf%C3%A9%231.mp3");
    {
        const ForgeSource src = pulseForgeSource();
        SCHECK(src.raw == "https://raw.githubusercontent.com/deatuamae67-crypto/pulseforge-c--oss/main/assets/menu/" &&
               src.media == "https://media.githubusercontent.com/media/deatuamae67-crypto/pulseforge-c--oss/main/assets/menu/" &&
               src.list.find("api.github.com/repos/deatuamae67-crypto/pulseforge-c--oss/contents/assets/menu") != std::string::npos);
        SCHECK(src.known.size() == 10 && std::all_of(src.known.begin(), src.known.end(), [](const std::string& n) { return forgeSafeName(n); }));
    }
#ifdef GH_AUDIO_TESTS
    // The fetch itself, from files standing in for GitHub (curl reads file://
    // addresses): an LFS track checked against its pointer, a plain track, a
    // track whose download does not match (left out), names that are not
    // tracks skipped; then the known tracks when the listing cannot be had,
    // those already in place not fetched again.
    if (!net::Http("").curl().empty()) {
        const fs::path srv = base / "server", data = base / "fetched";
        const std::string lfsTrack(3000, 'L'), plainTrack(4096, 'P');
        Sha256 h;
        h.update(lfsTrack.data(), lfsTrack.size());
        const std::string lfsSha = h.finishHex();
        const auto pointer = [](const std::string& sha, size_t size) {
            return "version https://git-lfs.github.com/spec/v1\noid sha256:" + sha + "\nsize " + std::to_string(size) + "\n";
        };
        put(srv / "raw" / "Life Letters.mp3", pointer(lfsSha, lfsTrack.size()));
        put(srv / "media" / "Life Letters.mp3", lfsTrack);
        put(srv / "raw" / "plain.ogg", plainTrack);
        put(srv / "raw" / "bad.mp3", pointer(std::string(64, 'a'), 5));
        put(srv / "media" / "bad.mp3", "wrong");
        put(srv / "list.json", R"([{"name":"Life Letters.mp3","type":"file"},{"name":"plain.ogg","type":"file"},
            {"name":"bad.mp3","type":"file"},{"name":"README.md","type":"file"},{"name":"../evil.mp3","type":"file"}])");
        const std::u8string gen8 = srv.generic_u8string();  // forward slashes on Windows too
        const std::string gen(gen8.begin(), gen8.end());
        const std::string url = "file://" + std::string(gen.front() == '/' ? "" : "/") + gen + "/";
        const fs::path menu = data / "pulseforge" / "assets" / "menu";
        {
            ForgeFetch f;
            f.start("", str(menu) + "/", {url + "list.json", url + "raw/", url + "media/", {"never.mp3"}});
            f.wait();
            SCHECK(!f.busy() && f.ready() == 2 && f.total() == 3 && f.error().find("bad.mp3") != std::string::npos);
        }
        std::string got;
        SCHECK(readTextFile(str(menu / "Life Letters.mp3"), got) && got == lfsTrack);
        SCHECK(readTextFile(str(menu / "plain.ogg"), got) && got == plainTrack);
        SCHECK(!fs::exists(menu / "bad.mp3") && !fs::exists(menu / "bad.mp3.got") && !fs::exists(menu / "bad.mp3.raw") &&
               !fs::exists(data / "pulseforge" / "assets" / "evil.mp3") && !fs::exists(menu / ".tracks.json"));
        std::vector<std::string> tracks = findPulseForgeTracks("", str(game) + "/", str(data) + "/", &where);
        SCHECK(tracks.size() == 2 && endsWith(tracks[0], "Life Letters.mp3") && endsWith(tracks[1], "plain.ogg"));
        fs::remove_all(srv / "raw");  // fetching anything again would fail now
        {
            ForgeFetch f;
            f.start("", str(menu) + "/", {url + "missing.json", url + "raw/", url + "media/", {"Life Letters.mp3", "plain.ogg", "x.txt"}});
            f.wait();
            SCHECK(f.ready() == 2 && f.total() == 2 && f.error().empty());
            // Turned off and on again: it starts again once it has stopped.
            f.cancel();
            f.wait();
            SCHECK(f.cancelled() && !f.busy());
            f.start("", str(menu) + "/", {url + "missing.json", url + "raw/", url + "media/", {"plain.ogg"}});
            f.wait();
            SCHECK(!f.cancelled() && f.ready() == 1 && f.total() == 1);
        }
    }
#endif
#ifdef GH_AUDIO_TESTS
    // Settings keep the style and the folder (settings.cpp is linked only
    // with the game's sources, when raylib is built).
    {
        Settings s;
        s.psychMenus = true;  // chosen again after 2.8.0 (issue #114): kept
        s.pulseForgeFolder = "/somewhere/PulseForge";
        s.notePreset = 2;  // Quant-Based (issue #50)
        s.ezSpam = true;   // issue #65
        s.iconBounce = kBouncePlank;
        s.modOpponentDrain = true;
        s.modDrainLevel = -0.5f;
        s.showcase = kShowcaseHaxePixel;  // issue #69
        s.showcaseGreen = true;
        s.doubleGhost = true;  // issue #74: off by default
        s.doubleGhostZoom = false;
        s.crossFadeMode = kCrossFadeEccentric;
        s.crossFadeLimitBf = 3;
        s.crossFadeLimitOpp = 7;
        s.pulseForgeDownload = false;  // issue #64
        s.playerStrums = false;  // issue #93
        s.botStrums = false;
        s.sustainAnim = 1;  // issue #99
        s.holdsOpaque = s.holdsUnder = true;  // issue #91
        s.renderBitrate = 0;  // issue #94: lossless
        s.colorblind = 2;  // issue #104: Deuteranopia
        s.colorblindSimulate = true;
        s.comboStackMethod = 1;  // No Limit
        s.renderedNotes = 3;  // Rendered/Skipped
        s.showcaseBoxes = 1;  // HaxePixel's boxes at once
        SCHECK(s.save(str(base / "settings.cfg")));
        Settings r;
        SCHECK(r.load(str(base / "settings.cfg")) && r.psychMenus && r.pulseForgeFolder == "/somewhere/PulseForge" && r.notePreset == 2);
        SCHECK(r.ezSpam && r.iconBounce == kBouncePlank && r.modOpponentDrain && std::fabs(r.modDrainLevel + 0.5f) < 1e-4f);
        SCHECK(Settings().iconBounce == kBounceNewPsych && !Settings().ezSpam);
        SCHECK(r.showcase == kShowcaseHaxePixel && r.showcaseGreen && Settings().showcase == kShowcaseOff && !Settings().showcaseGreen);
        SCHECK(std::string(kShowcaseNames[kShowcaseJsV2]) == "JS (V2)" && std::string(kShowcaseNames[kShowcaseAmz]) == "AMZ");
        SCHECK(r.doubleGhost && !r.doubleGhostZoom && r.crossFadeMode == kCrossFadeEccentric && r.crossFadeLimitBf == 3 &&
               r.crossFadeLimitOpp == 7);
        SCHECK(!Settings().doubleGhost && Settings().doubleGhostZoom && Settings().crossFadeMode == kCrossFadeMasses &&
               Settings().crossFadeLimitBf == 1 && Settings().crossFadeLimitOpp == 4);
        SCHECK(std::string(kCrossFadeNames[kCrossFadeMasses]) == "Mid-Fight Masses" && std::string(kCrossFadeNames[kCrossFadeOff]) == "Off");
        // HaxePixel's boxes group the thousands with dots (issue #85): 4.340.992, any size.
        SCHECK(Count(uint64_t(4340992)).shown(80, '.') == "4.340.992" && Count(uint64_t(0)).shown(80, '.') == "0");
        SCHECK(Count(uint64_t(999)).shown(80, '.') == "999" && Count(uint64_t(1000)).shown(80, '.') == "1.000");
        SCHECK((Count(uint64_t(4341004)) + Count(uint64_t(4282588))).shown(80, '.') == "8.623.592");
        SCHECK(!Settings().psychMenus && Settings().psychUi);  // PulseForge's look by default (issue #114)
        {   // Settings from before 2.8.0: PulseForge's look, once
            std::ofstream(str(base / "old.cfg")) << "psychUi=1\npsychMenus=1\neditorTheme=0\n";
            Settings o;
            SCHECK(o.load(str(base / "old.cfg")) && !o.psychMenus && o.psychUi && o.editorTheme == 4);
        }
        SCHECK(!r.pulseForgeDownload && Settings().pulseForgeDownload);
        SCHECK(!r.playerStrums && !r.botStrums && r.sustainAnim == 1);
        SCHECK(Settings().playerStrums && Settings().botStrums && Settings().sustainAnim == 0);
        SCHECK(r.holdsOpaque && r.holdsUnder && !Settings().holdsOpaque && !Settings().holdsUnder);
        SCHECK(r.renderBitrate == 0 && Settings().renderBitrate == 20);
        SCHECK(r.colorblind == 2 && r.colorblindSimulate && Settings().colorblind == 0 && !Settings().colorblindSimulate);
        SCHECK(r.comboStackMethod == 1 && Settings().comboStackMethod == 0);
        SCHECK(r.renderedNotes == 3 && Settings().renderedNotes == 1);
        SCHECK(r.showcaseBoxes == 1 && Settings().showcaseBoxes == 0);
        {   // Rendered notes on or off before 2.8.0: on is the note counter's
            std::ofstream(str(base / "old.cfg")) << "renderedNotes=1\n";
            Settings o;
            SCHECK(o.load(str(base / "old.cfg")) && o.renderedNotes == 1);
            std::ofstream(str(base / "old.cfg")) << "renderedNotes=0\n";
            SCHECK(o.load(str(base / "old.cfg")) && o.renderedNotes == 0);
        }
        // JS (V2 White Text) (issue #98) after the presets saved before it, which keep their numbers.
        SCHECK(kShowcaseHaxePixel == 4 && kShowcaseJsV2White == 5 && kShowcaseCount == 6);
        SCHECK(std::string(kShowcaseNames[kShowcaseJsV2White]) == "JS (V2 White Text)" &&
               std::string(kShowcaseNames[kShowcaseHaxePixel]) == "HaxePixel's Version");
        s.showcase = kShowcaseJsV2White;
        SCHECK(s.save(str(base / "settings.cfg")));
        SCHECK(r.load(str(base / "settings.cfg")) && r.showcase == kShowcaseJsV2White);
    }
#endif
    // Every character of the language tables has a letter.
    std::vector<unsigned> have;
    for (const auto& g : pfletters::kFont8x8) have.push_back(g.cp);
    std::sort(have.begin(), have.end());
    SCHECK(std::adjacent_find(have.begin(), have.end()) == have.end());
    size_t missing = 0;
    for (const i18n::Language& l : i18n::languages()) {
        std::string text;
        if (std::string(l.code) == "en" || !readTextFile(std::string(GH_SOURCE_DIR) + "/assets/lang/" + l.code + ".txt", text)) continue;
        for (size_t k = 0; k < text.size();) {
            const unsigned char c = (unsigned char)text[k];
            unsigned cp = c;
            size_t len = 1;
            if (c >= 0xF0) { cp = c & 7; len = 4; }
            else if (c >= 0xE0) { cp = c & 15; len = 3; }
            else if (c >= 0xC0) { cp = c & 31; len = 2; }
            for (size_t j = 1; j < len && k + j < text.size(); ++j) cp = cp << 6 | ((unsigned char)text[k + j] & 63);
            k += len;
            if (cp < 0x20) continue;  // line ends and tabs
            if (!std::binary_search(have.begin(), have.end(), cp)) {
                if (missing++ < 5) std::printf("    no 8x8 letter for U+%04X (%s)\n", cp, l.code);
            }
        }
    }
    SCHECK(missing == 0);
    fs::remove_all(base);
}


// Other languages (issue #36): a table maps the English text to the
// language's, the device's language is followed on Auto, and a text with no
// translation (a song's name) stays as it is.
void testLanguages() {
    std::vector<std::pair<std::string, std::string>> rows;
    i18n::parseTable("\xEF\xBB\xBF# comment\nOptions\tOp\xC3\xA7\xC3\xB5" "es\r\nScore: %s\t\tPontua\xC3\xA7\xC3\xA3o: %s\n"
                     "Two\\nlines\tDuas\\nlinhas\nno tab here\n\tno key\n", rows);
    SCHECK(rows.size() == 3 && rows[0].first == "Options" && rows[0].second == "Op\xC3\xA7\xC3\xB5" "es" &&
           rows[1].second == "Pontua\xC3\xA7\xC3\xA3o: %s" && rows[2].first == "Two\nlines" && rows[2].second == "Duas\nlinhas");
    SCHECK(i18n::languageCode("pt-PT") == "pt" && i18n::languageCode("es_ES.UTF-8") == "es" && i18n::languageCode("Portuguese") == "pt" &&
           i18n::languageCode("de") == "de" && i18n::languageCode("") == "");
    const fs::path base = fs::temp_directory_path() / "gh_lang";
    fs::remove_all(base);
    fs::create_directories(base / "lang");
    put(base / "lang" / "pt.txt", "Options\tOp\xC3\xA7\xC3\xB5" "es\n%s misses\t%s falhas\n");
    const std::string assets = str(base) + "/";
    i18n::setLanguage("auto", "pt_PT.UTF-8", assets);  // the device's language
    SCHECK(i18n::current() == "pt" && i18n::tr("Options") == "Op\xC3\xA7\xC3\xB5" "es" && i18n::tr("Bopeebo") == "Bopeebo" &&
           std::string(i18n::trf("%s misses")) == "%s falhas");
    i18n::setLanguage("auto", "ja-JP", assets);  // one the game does not speak: English
    SCHECK(i18n::current() == "en" && i18n::tr("Options") == "Options");
    i18n::setLanguage("pt", "en-US", assets);  // chosen over the device's
    SCHECK(i18n::current() == "pt" && i18n::tr("Options") != "Options");
    {
        const i18n::Untranslated asIs;  // a script being edited, what the player types: as it is
        SCHECK(i18n::trText("Options") == "Options");
    }
    SCHECK(i18n::trText("Options") == "Op\xC3\xA7\xC3\xB5" "es");
    i18n::setLanguage("es", "", assets);  // no table for it here: English
    SCHECK(i18n::current() == "en" && i18n::tr("Options") == "Options");
    i18n::setLanguage("en", "", assets);
    fs::remove_all(base);
    // Every table the game ships parses, and its keys are texts the game has.
    for (const i18n::Language& l : i18n::languages()) {
        if (std::string(l.code) == "en") continue;
        std::string text;
        const bool have = readTextFile(std::string(GH_SOURCE_DIR) + "/assets/lang/" + l.code + ".txt", text);
        SCHECK(have);
        std::vector<std::pair<std::string, std::string>> t;
        SCHECK(i18n::parseTable(text, t) && t.size() > 100);
        size_t formats = 0, bad = 0;
        for (const auto& [from, to] : t) {
            const auto count = [](const std::string& x) {
                size_t n = 0;
                for (size_t i = 0; i + 1 < x.size(); ++i)
                    if (x[i] == '%' && x[i + 1] != '%') ++n;
                return n;
            };
            formats += count(from) > 0;
            bad += count(from) != count(to);  // a format keeps its numbers
        }
        if (bad) std::printf("    %s.txt: %zu translations lose or gain a %%\n", l.code, bad);
        SCHECK(bad == 0);
    }
}

void testThrCharts() {
    using namespace thrw;
    const fs::path base = fs::temp_directory_path() / "gh_thr";
    fs::remove_all(base);
    fs::create_directories(base);
    std::string err;
    // Written and read back: sides, lanes, holds, types (a Hurt Note is a mine), stacks listed.
    Chart c;
    c.title = "Thr Song";
    c.keys = 4;
    c.speed = 2.7;
    c.events = {{250, "Hey!", "BF", "0.6"}};
    auto add = [&](double t, int lane, int side, float len, const std::string& type, uint32_t count) {
        Note n;
        n.time = t;
        n.lane = uint16_t(lane);
        n.side = uint8_t(side);
        n.length = len;
        if (!type.empty()) applyNoteType(type, n, c);
        c.notes.push_back(n);
        c.setCount(c.notes.back(), Count(count));
    };
    add(0, 0, 1, 0, "", 1);
    add(500, 3, 0, 750, "", 1);
    add(1000, 2, 1, 0, "Hurt Note", 1);
    add(1500, 1, 1, 0, "", 70000);  // past one filter block of 65,536
    c.tempo = {{0, 150, 0}, {2000, 180, 0}};  // a change inside the second 4-beat section
    c.finalize(150);
    SCHECK(writeThrChart(str(base / "a.thr"), c, err) && isThrChart(str(base / "a.thr")) && countChartKind(str(base / "a.thr")) == CountChartKind::Thr);
    Chart r;
    SCHECK(loadChartFile(str(base / "a.thr"), "Normal", r, err) && r.title == "Thr Song" && r.keys == 4 && std::fabs(r.speed - 2.7) < 1e-9);
    SCHECK(r.notes.size() == 4 && r.playerNotes == Count(70002) && r.opponentNotes == Count(1) && r.events.size() == 1 &&
           std::fabs(r.bpmAt(0) - 150) < 1e-9);
    // The tempo map comes back from the sections, the change where it was.
    SCHECK(std::fabs(r.bpmAt(1999) - 150) < 1e-9 && std::fabs(r.bpmAt(2001) - 180) < 1e-9 && std::fabs(r.bpmAt(9000) - 180) < 1e-9);
    SCHECK(std::fabs(r.msAtBeat(10) - c.msAtBeat(10)) < 1e-6);
    {
        // A change a fraction of a millisecond after a section starts (the
        // second section starts at 1600 ms) comes back there, not a section later.
        Chart near = c;
        near.tempo = {{0, 150, 0}, {1600.3, 180, 0}};
        near.finalize(150);
        Chart nr;
        SCHECK(writeThrChart(str(base / "near.thr"), near, err) && loadChartFile(str(base / "near.thr"), "Normal", nr, err));
        SCHECK(std::fabs(nr.bpmAt(1600.2) - 150) < 1e-9 && std::fabs(nr.bpmAt(1600.4) - 180) < 1e-9 && std::fabs(nr.bpmAt(3000) - 180) < 1e-9);
        // 200,000 changes: a section each, every one read back.
        Chart many = c;
        many.tempo.clear();
        for (int i = 0; i < 200000; ++i) many.tempo.push_back({i * 10.0, i % 2 ? 151.0 : 150.0, 0});
        many.finalize(150);
        SCHECK(writeThrChart(str(base / "many.thr"), many, err));
        Chart mr;
        SCHECK(loadChartFile(str(base / "many.thr"), "Normal", mr, err) && mr.tempo.size() == 200000 &&
               std::fabs(mr.bpmAt(1234567.0) - 150) < 1e-9 && std::fabs(mr.bpmAt(1234577.0) - 151) < 1e-9);
        if (mr.tempo.size() != 200000) std::printf("    many.thr: %zu tempo points back\n", mr.tempo.size());
    }
    if (r.notes.size() == 4) {
        SCHECK(r.notes[1].side == 0 && r.notes[1].lane == 3 && std::fabs(r.notes[1].length - 750) < 1e-3);
        SCHECK(r.notes[2].kind == kMine && r.noteTypes[r.notes[2].type] == "Hurt Note");
        SCHECK(r.notes[3].lane == 1 && r.countOf(r.notes[3]) == Count(70000));
    }
    // Type names that need escaping in the metadata, and notes whose GF
    // singer or alt animation came from their section or a flag of their own
    // rather than a type: kept as types, read back with the same flags.
    {
        Chart q;
        q.keys = 4;
        auto addq = [&](double t, int lane, int side, const std::string& type, uint8_t flags) {
            Note n;
            n.time = t;
            n.lane = uint16_t(lane);
            n.side = uint8_t(side);
            if (!type.empty()) applyNoteType(type, n, q);
            n.flags = uint8_t(n.flags | flags);
            q.notes.push_back(n);
        };
        addq(0, 0, 1, "Say \"Hi\" \\ there", 0);
        addq(100, 1, 1, "", kFlagGF);
        addq(200, 2, 0, "", kFlagAlt);
        addq(300, 3, 1, "", kFlagGF | kFlagAlt);
        q.finalize(120);
        Chart qr;
        SCHECK(writeThrChart(str(base / "q.thr"), q, err) && loadChartFile(str(base / "q.thr"), "Normal", qr, err) && qr.notes.size() == 4);
        if (qr.notes.size() == 4) {
            SCHECK(qr.noteTypes[qr.notes[0].type] == "Say \"Hi\" \\ there");
            SCHECK((qr.notes[1].flags & kFlagGF) && !(qr.notes[1].flags & kFlagAlt));
            SCHECK((qr.notes[2].flags & kFlagAlt) && !(qr.notes[2].flags & kFlagGF));
            SCHECK((qr.notes[3].flags & kFlagGF) && (qr.notes[3].flags & kFlagAlt));
        }
    }
    // The camera turning inside a four-beat section (two beats in, at 120
    // BPM) comes back where it turned, not a section later.
    {
        Chart cam;
        cam.keys = 4;
        for (double t : {0.0, 1500.0, 3500.0}) {
            Note n;
            n.time = t;
            n.side = 1;
            cam.notes.push_back(n);
        }
        cam.tempo = {{0, 120, 0}};
        cam.focus = {{0, 1}, {1000, 0}, {3000, 1}};
        cam.finalize(120);
        Chart cr;
        SCHECK(writeThrChart(str(base / "cam.thr"), cam, err) && loadChartFile(str(base / "cam.thr"), "Normal", cr, err));
        SCHECK(cr.focusAt(500) == 1 && cr.focusAt(1500) == 0 && cr.focusAt(2500) == 0 && cr.focusAt(3500) == 1);
        SCHECK(std::fabs(cr.msAtBeat(8) - 4000) < 1e-6);  // the beats are as they were
    }
    // strand's own layout, packed with Zstandard: noteData under keyCount on
    // the side of the section's mustHit (not psych_v1).
    auto sectionRec = [](uint64_t notes, bool must) {
        std::string p(40, '\0');
        p.replace(8, 4, le(notes & 0xFFFFFFFFu, 4));
        p.replace(12, 4, le(must ? 1 : 0, 4));
        p.replace(32, 4, le(notes >> 32, 4));
        return p;
    };
    std::string sections = le(0x534C4254u, 4) + std::string(4, '\0') + f64(2) + std::string(16, '\0');
    // The second section begins after two beats despite the stored four.
    // Its explicit start controls both the camera change and the new tempo.
    auto first = sectionRec(2, true), second = sectionRec(2, false);
    first.replace(16, 16, f64(120) + f64(4));
    second.replace(0, 8, f64(1000));
    second.replace(16, 16, f64(180) + f64(4));
    sections += first + second;
    auto noteRec = [](double t, int data) { return f64(t) + f32(0) + le(uint32_t(data), 2) + le(0, 2); };
    std::string notes = le(0x4E4C4254u, 4) + std::string(4, '\0') + f64(4) + std::string(16, '\0');
    notes += noteRec(0, 0) + noteRec(100, 5) + noteRec(2000, 2) + noteRec(2100, 7);
    const std::string meta = R"({"song":{"song":"Strand","bpm":120,"speed":1.5},"tbl":{"parts":[{"prefix":"","keyCount":4,"types":[null],"notesPerFile":4194304,"noteFiles":1,"noteCount":4}]}})";
    put(base / "b.thr", zip({entry("strand-metadata.json", meta, 93), entry("notes/sections.bin", sections, 93),
                             entry("notes/notes-00000.bin", notes, 0)}));
    Chart b;
    SCHECK(loadChartFile(str(base / "b.thr"), "Normal", b, err) && b.notes.size() == 4 && b.title == "Strand");
    if (b.notes.size() == 4) {
        SCHECK(b.notes[0].side == 1 && b.notes[0].lane == 0 && b.notes[1].side == 0 && b.notes[1].lane == 1);  // mustHit: 0-3 the player's
        SCHECK(b.notes[2].side == 0 && b.notes[2].lane == 2 && b.notes[3].side == 1 && b.notes[3].lane == 3);  // not: the opponent's
    }
    // LZMA (method 14) is named in the error.
    put(base / "c.thr", zip({entry("x-metadata.json", meta, 0), entry("notes/sections.bin", sections, 14), entry("notes/notes-00000.bin", notes, 0)}));
    Chart lz;
    SCHECK(!loadChartFile(str(base / "c.thr"), "Normal", lz, err) && err.find("LZMA") != std::string::npos);
    // In a song's folder, and through the converter.
    put(base / "songs" / "Thr Song" / "Inst.ogg", "x");
    fs::copy_file(base / "a.thr", base / "songs" / "Thr Song" / "thr song.thr");
    SongScan sc;
    scanSongsDir(str(base / "songs"), sc);
    const SongEntry* e = byTitle(sc, "Thr Song");
    SCHECK(e && !e->autoChart && e->chartPaths.size() == 1 && endsWith(e->chartPaths[0], ".thr"));
    // Read into any other format, and made into a .thr again (2.5.0).
#ifdef GH_ENABLE_GHX
    {
        ChartConvertInfo info;
        SCHECK(convertChart(str(base / "a.thr"),str(base / "a.ghx"),err,&info) && info.notes==Count(70003));
        Chart individual;
        SCHECK(loadChartFile(str(base / "a.ghx"),"Normal",individual,err) && individual.notes.size()==70003 &&
               individual.playerNotes==r.playerNotes && individual.opponentNotes==r.opponentNotes &&
               individual.events.size()==1 && std::fabs(individual.bpmAt(2001)-180)<1e-9);
        if (individual.notes.size()==70003) {
            SCHECK(individual.notes[1].length==750 && individual.notes[2].kind==kMine &&
                   individual.notes.back().time==1500 && individual.countOf(individual.notes.back())==Count(1));
        }
        SCHECK(convertChart(str(base / "b.thr"),str(base / "b.ghx"),err,&info) && info.notes==Count(4));
        Chart legacy;
        SCHECK(loadChartFile(str(base / "b.ghx"),"Normal",legacy,err) && legacy.notes.size()==4 &&
               legacy.notes[0].side==1 && legacy.notes[1].side==0 && legacy.notes[2].side==0 && legacy.notes[3].side==1);
        SCHECK(legacy.sections.size()==2 && legacy.sections[0].beats==2 && legacy.sections[1].timeMs==1000 &&
               legacy.focusAt(999)==1 && legacy.focusAt(1000)==0 && legacy.bpmAt(999)==120 && legacy.bpmAt(1000)==180);
        auto backwards = sections;
        backwards.replace(32+40,8,f64(-1));
        put(base / "backwards.thr", zip({entry("strand-metadata.json",meta,0),entry("notes/sections.bin",backwards,0),
                                        entry("notes/notes-00000.bin", notes,0)}));
        SCHECK(!convertChart(str(base / "backwards.thr"),str(base / "badtime.ghx"),err) && !fs::exists(base / "badtime.ghx"));
        auto damaged = entry("notes/notes-00000.bin",notes,93);
        damaged.crc ^= 1;
        put(base / "badcrc.thr", zip({entry("strand-metadata.json",meta,0),entry("notes/sections.bin",sections,0),damaged}));
        SCHECK(!convertChart(str(base / "badcrc.thr"),str(base / "badcrc.ghx"),err) && !fs::exists(base / "badcrc.ghx"));
        put(base / "truncated.thr", zip({entry("strand-metadata.json", meta, 0), entry("notes/sections.bin",sections,0),
                                       entry("notes/notes-00000.bin", notes.substr(0,notes.size()-1),0)}));
        SCHECK(!convertChart(str(base / "truncated.thr"),str(base / "bad.ghx"),err) && !fs::exists(base / "bad.ghx"));
    }
#else
    SCHECK(convertChartFile(str(base / "a.thr"), str(base / "a.ghx")) != 0 && !fs::exists(base / "a.ghx"));
#endif
    SCHECK(convertChartFile(str(base / "a.thr"), str(base / "a.ghc")) == 0 &&
           convertChartFile(str(base / "a.ghc"), str(base / "back.thr")) == 0);
    Chart back, back2;
    SCHECK(loadChartFile(str(base / "a.ghc"), "Normal", back, err) && back.playerNotes == r.playerNotes && back.notes.size() == r.notes.size());
    SCHECK(loadChartFile(str(base / "back.thr"), "Normal", back2, err) && back2.playerNotes == r.playerNotes &&
           back2.opponentNotes == r.opponentNotes && back2.notes.size() == r.notes.size() && !back2.compressedSpam);
    fs::remove_all(base);
}

void testJsonMerge() {
    using namespace mergetest;
    const fs::path base = fs::temp_directory_path() / "gh_merge";
    fs::remove_all(base);
    fs::create_directories(base);
    std::string err;
    // Overlay: the same 4 sections in both parts, the first part's notes in
    // sections 0-1, the second's in 2-3 (one stacked three times).
    put(base / "song-2.json", chart("song", 4, {{}, {}, {"[4000,0,0]", "[4500,5,0]"}, {"[6000,1,0]", "[6000,1,0]", "[6000,1,0]"}},
                                    "[[100,[[\"Hey!\",\"BF\",\"0.6\"]]]]"));
    put(base / "song-1.json", chart("song", 4, {{"[0,0,0]", "[500,4,250]"}, {"[2000,2,0]"}}, "[[100,[[\"Hey!\",\"BF\",\"0.6\"]]]]"));
    put(base / "song-10.json", chart("song", 4, {}));
    std::vector<MergePart> parts = {inspectPart(str(base / "song-10.json")), inspectPart(str(base / "song-2.json")),
                                    inspectPart(str(base / "song-1.json"))};
    orderParts(parts);
    SCHECK(parts[0].name == "song-1.json" && parts[1].name == "song-2.json" && parts[2].name == "song-10.json");
    SCHECK(parts[0].ok && parts[0].sections == 4 && parts[0].notes == 3 && parts[1].notes == 5 && parts[0].spanMs == 8000);
    SCHECK(detectMergeMode(parts) == MergeMode::Overlay);
    MergeResult res;
    SCHECK(mergeChartParts({str(base / "song-1.json"), str(base / "song-2.json")}, str(base / "merged.json"), MergeMode::Auto, res, err));
    SCHECK(res.mode == MergeMode::Overlay && res.notes == 8 && res.sections == 4 && res.events == 1);
    auto both = plays(str(base / "song-1.json"));
    for (const auto& n : plays(str(base / "song-2.json"))) both.push_back(n);
    std::sort(both.begin(), both.end());
    SCHECK(plays(str(base / "merged.json")) == both);  // every note where and whose it was
    Chart m;
    SCHECK(loadChartFile(str(base / "merged.json"), "Normal", m, err) && m.events.size() == 1 && m.playerNotes + m.opponentNotes == Count(8));
    // Append, the second part's notes from 0 again: they go after the first part.
    put(base / "a-1.json", chart("a", 2, {{"[0,0,0]"}, {"[2500,1,0]"}}));
    put(base / "a-2.json", chart("a", 3, {{"[0,2,0]"}, {}, {"[4100,3,0]"}}, "[[50,[[\"Hey!\",\"GF\",\"\"]]]]"));
    std::vector<MergePart> ap = {inspectPart(str(base / "a-1.json")), inspectPart(str(base / "a-2.json"))};
    SCHECK(detectMergeMode(ap) == MergeMode::Append);
    SCHECK(mergeChartParts({str(base / "a-1.json"), str(base / "a-2.json")}, str(base / "a.json"), MergeMode::Auto, res, err));
    SCHECK(res.mode == MergeMode::Append && res.sections == 5 && res.notes == 4);
    auto ap2 = plays(str(base / "a.json"));
    SCHECK(ap2.size() == 4 && std::get<0>(ap2[2]) == 4000 && std::get<0>(ap2[3]) == 8100);  // moved by 4 s (2 sections)
    Chart a;
    SCHECK(loadChartFile(str(base / "a.json"), "Normal", a, err) && a.events.size() == 1 && a.events[0].timeMs == 4050);
    // Append, slices of a song that kept their times: nothing moves.
    put(base / "b-1.json", chart("b", 2, {{"[0,0,0]"}, {"[2500,1,0]"}}));
    put(base / "b-2.json", chart("b", 2, {{"[4000,2,0]"}, {"[6100,3,0]"}}));
    std::vector<MergePart> bp = {inspectPart(str(base / "b-1.json")), inspectPart(str(base / "b-2.json"))};
    SCHECK(detectMergeMode(bp) == MergeMode::Append);
    SCHECK(mergeChartParts({str(base / "b-1.json"), str(base / "b-2.json")}, str(base / "b.json"), MergeMode::Auto, res, err));
    auto bp2 = plays(str(base / "b.json"));
    SCHECK(bp2.size() == 4 && std::get<0>(bp2[2]) == 4000 && std::get<0>(bp2[3]) == 6100 && std::get<1>(bp2[3]) == 0);
    // Psych 1.0 charts keep their shape.
    put(base / "v1-1.json", "{\"song\":\"v\",\"format\":\"psych_v1\",\"bpm\":100,\"notes\":[{\"sectionNotes\":[[0,0,0]],\"mustHitSection\":true,\"sectionBeats\":4}],\"events\":[]}");
    put(base / "v1-2.json", "{\"song\":\"v\",\"format\":\"psych_v1\",\"bpm\":100,\"notes\":[{\"sectionNotes\":[[1200,5,0]],\"mustHitSection\":true,\"sectionBeats\":4}],\"events\":[]}");
    SCHECK(mergeChartParts({str(base / "v1-1.json"), str(base / "v1-2.json")}, str(base / "v1.json"), MergeMode::Overlay, res, err));
    {
        std::ifstream in(base / "v1.json");
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        SCHECK(text.rfind("{\"song\":\"v\",\"format\":\"psych_v1\"", 0) == 0 && res.notes == 2);
    }
    // Parts whose notes wait on disk merge the same.
    g_mergeSpillAbove = 1;
    SCHECK(mergeChartParts({str(base / "song-1.json"), str(base / "song-2.json")}, str(base / "spilled.json"), MergeMode::Auto, res, err));
    SCHECK(res.notes == 8 && plays(str(base / "spilled.json")) == both);
    SCHECK(mergeChartParts({str(base / "a-1.json"), str(base / "a-2.json")}, str(base / "spilled.json"), MergeMode::Auto, res, err));
    SCHECK(res.notes == 4 && plays(str(base / "spilled.json")) == ap2);
    g_mergeSpillAbove = size_t(1) << 20;
    SCHECK(!fs::exists(base / "spilled.json.notes0.tmp") && !fs::exists(base / "spilled.json.part"));
    // Cancelled: no file is left.
    std::atomic<bool> stop{true};
    SCHECK(!mergeChartParts({str(base / "song-1.json"), str(base / "song-2.json")}, str(base / "c.json"), MergeMode::Auto, res, err,
                            nullptr, &stop) &&
           !fs::exists(base / "c.json") && !fs::exists(base / "c.json.part"));
    // A part that is not a chart is named in the error.
    put(base / "bad-3.json", "{\"song\":{\"song\":\"x\"}}");
    SCHECK(!mergeChartParts({str(base / "song-1.json"), str(base / "bad-3.json")}, str(base / "x.json"), MergeMode::Auto, res, err) &&
           err.find("bad-3") != std::string::npos);
    // Issue #77: parts in any format the game reads - .ghc, .ghn, .thr, JSON,
    // mixed - merged into any of its formats, every note where it was.
    {
        Chart p1, p2;
        SCHECK(loadChartFile(str(base / "song-1.json"), "Normal", p1, err) && loadChartFile(str(base / "song-2.json"), "Normal", p2, err));
        SCHECK(writeChartAsGhc(str(base / "fmt-1.ghc"), p1, err) && writeGhn(str(base / "fmt-2.ghn"), p2, err) &&
               writeThrChart(str(base / "fmt-3.thr"), p2, err));
        const MergePart g = inspectPart(str(base / "fmt-1.ghc")), t = inspectPart(str(base / "fmt-3.thr"));
        SCHECK(g.ok && g.notes == 3 && t.ok && t.notes == 5);
        SCHECK(!mergeChartParts({str(base / "fmt-1.ghc"), str(base / "fmt-2.ghn")}, str(base/"mixed.ghx"), MergeMode::Overlay, res, err) && !fs::exists(base/"mixed.ghx"));
        for (const char* ext : {".json", ".ghc", ".thr", ".bin"}) {
            const std::string out = str(base / (std::string("mixed") + ext));
            SCHECK(mergeChartParts({str(base / "fmt-1.ghc"), str(base / "fmt-2.ghn")}, out, MergeMode::Overlay, res, err));
            SCHECK(res.notes == 8 && plays(out) == both && res.written == out);
        }
        // Past a billion notes: the .ghx asked for, every note listed (issue #124).
        {
            Chart big = p1;
            big.setCount(big.notes.front(), Count(uint64_t(3000000000ull)));
            big.finalize(big.tempo.empty() ? 120 : big.tempo.front().bpm);
            SCHECK(writeChartAsGhc(str(base / "fmt-big.ghc"), big, err));
            SCHECK(!mergeChartParts({str(base / "fmt-big.ghc"), str(base / "fmt-2.ghn")}, str(base / "past.ghx"), MergeMode::Overlay, res, err) &&
                   !fs::exists(base / "past.ghx") && !fs::exists(base / "past.ghc"));
            SCHECK(mergeChartParts({str(base / "fmt-big.ghc"), str(base / "fmt-2.ghn")}, str(base / "past.ghc"), MergeMode::Overlay, res, err));
            Chart pc;
            const bool loaded=loadChartFile(res.written, "Normal", pc, err);
            const auto expectedTotal=big.playerNotes+big.opponentNotes+p2.playerNotes+p2.opponentNotes;
            SCHECK(loaded);
            SCHECK(loaded && pc.playerNotes+pc.opponentNotes==expectedTotal);
            // 2.8.0 marks legacy counts as compressed spam only for the
            // applicable legacy wire version or totals beyond uint64.
            // Regardless of that flag, grouped counts must not enter GHX.
            SCHECK(loaded && Count(uint64_t(pc.notes.size()))<expectedTotal &&
                   std::any_of(pc.notes.begin(),pc.notes.end(),[&](const Note& n){return pc.countOf(n)>Count(1);}));
            if(loaded)SCHECK(!writeChartAsGhx(str(base/"past-rejected.ghx"),pc,err)&&!fs::exists(base/"past-rejected.ghx"));
        }
        // (The game's other old formats are read, never written.)
        for (const char* ext : {".ghb", ".ghn"}) {
            const std::string out = str(base / (std::string("mixed-old") + ext));
            SCHECK(!mergeChartParts({str(base / "fmt-1.ghc"), str(base / "fmt-2.ghn")}, out, MergeMode::Overlay, res, err) && !fs::exists(out));
        }
        SCHECK(!mergeChartParts({str(base / "song-1.json"), str(base / "fmt-3.thr")}, str(base / "mixed2.ghx"), MergeMode::Overlay, res, err) && !fs::exists(base / "mixed2.ghx"));
        SCHECK(mergeChartParts({str(base / "song-1.json"), str(base / "fmt-3.thr")}, str(base / "mixed2.ghc"), MergeMode::Overlay, res, err));
        SCHECK(plays(str(base / "mixed2.ghc")) == both);
        Chart mc;
        SCHECK(loadChartFile(str(base / "mixed2.ghc"), "Normal", mc, err) && mc.events.size() == 1);
#ifdef GH_ENABLE_GHX
        // Encode the original explicit JSON before merging: the resident
        // GHX reader retains duplicates as separate records, not counters.
        SCHECK(convertChartFile(str(base/"song-1.json"),str(base/"explicit1.ghx"))==0);
        SCHECK(convertChartFile(str(base/"song-2.json"),str(base/"explicit2.ghx"))==0);
        auto exact=plays(str(base/"explicit1.ghx"));
        for(const auto& n:plays(str(base/"explicit2.ghx")))exact.push_back(n);
        std::sort(exact.begin(),exact.end());
        SCHECK(exact.size()==8);
        SCHECK(mergeChartParts({str(base/"explicit1.ghx"),str(base/"explicit2.ghx")},str(base/"mixed2.ghx"),MergeMode::Overlay,res,err));
        SCHECK(res.notes==8&&plays(str(base/"mixed2.ghx"))==exact);
        SCHECK(mergeChartParts({str(base / "mixed2.ghx"), str(base / "song-1.json")}, str(base / "mixed3.json"), MergeMode::Overlay, res, err) &&
               res.notes == 11);
        g_mergeSpillAbove=1;
        SCHECK(mergeChartParts({str(base/"explicit1.ghx"),str(base/"explicit2.ghx")},str(base/"spilled.ghx"),MergeMode::Overlay,res,err));
        SCHECK(res.notes==8&&plays(str(base/"spilled.ghx"))==exact);
        g_mergeSpillAbove=size_t(1)<<20;
#endif
        g_mergeSpillAbove = 1;
        SCHECK(mergeChartParts({str(base / "fmt-1.ghc"), str(base / "fmt-3.thr")}, str(base / "spilled.ghc"), MergeMode::Overlay, res, err));
        SCHECK(res.notes == 8 && plays(str(base / "spilled.ghc")) == both);
        g_mergeSpillAbove = size_t(1) << 20;
        // A format the game does not write is refused before anything is read.
        SCHECK(!mergeChartParts({str(base / "fmt-1.ghc")}, str(base / "x.txt"), MergeMode::Overlay, res, err) &&
               err.find(".ghx") != std::string::npos && !fs::exists(base / "x.txt"));
        // Issue #78: the chart converter writes Psych's JSON from any format too.
        ChartConvertInfo ci;
        SCHECK(convertChart(str(base / "fmt-3.thr"), str(base / "back.json"), err, &ci) && ci.notes == Count(5) && ci.outBytes > 0);
        SCHECK(plays(str(base / "back.json")) == plays(str(base / "song-2.json")));
        SCHECK(!convertChart(str(base / "fmt-3.thr"), str(base / "back.txt"), err) && !fs::exists(base / "back.txt"));
        // A song offset (Psych 1.0's) and the song's other keys go with the
        // chart into JSON and .ghx: its notes stay where they were against
        // the audio.
        put(base / "off.json",
            "{\"song\":{\"song\":\"o\",\"bpm\":120,\"speed\":2,\"offset\":750,\"arrowSkin\":\"skins/x\","
            "\"ghScriptTimes\":{\"a.lua\":[0,1000]},\"notes\":[{\"mustHitSection\":true,\"sectionNotes\":[[1000,0,0]]}],"
            "\"events\":[]}}");
        Chart src;
        SCHECK(loadChartFile(str(base / "off.json"), "Normal", src, err));
#ifdef GH_ENABLE_GHX
        for (const char* ext : {".json", ".ghx", "-streamed.ghx"}) {
#else
        for (const char* ext : {".json"}) {
#endif
            const std::string out = str(base / (std::string("off-out") + ext));
            // Legacy JSON supports title edits. Strict GHX imports an
            // explicit source without projecting its numeric fields through
            // the gameplay chart. The second GHX uses the first as-is.
            const bool ghx=endsWithI(out,".ghx");
            const bool streamed=endsWithI(out,"-streamed.ghx");
            if(ghx&&!streamed){
                const auto rejected=str(base/"off-renamed.ghx");
                SCHECK(!convertChart(str(base/"off.json"),rejected,err,&ci,"Offset")&&!fs::exists(rejected));
            }
            SCHECK(streamed ? convertChart(str(base/"off-out.ghx"),out,err,&ci)
                            : convertChart(str(base/"off.json"),out,err,&ci,ghx?"":"Offset"));
            Chart oc;
            SCHECK(loadChartFile(out, "Normal", oc, err) && std::fabs(oc.songOffsetMs - 750) < 1e-9 && oc.arrowSkin == "skins/x" &&
                   oc.extra("ghScriptTimes") && oc.title == (ghx?src.title:"Offset") && oc.notes.size() == 1 && std::fabs(oc.notes[0].time - 1000) < 1e-6);
            // Each key's JSON as it was: the script times read back the same.
            SCHECK(oc.extra("ghScriptTimes") && src.extra("ghScriptTimes") && *oc.extra("ghScriptTimes") == *src.extra("ghScriptTimes"));
        }
        SCHECK(convertChart(str(base / "off.json"), str(base / "off-same.json"), err, &ci));
        Chart same;
        SCHECK(loadChartFile(str(base / "off-same.json"), "Normal", same, err) && std::fabs(same.songOffsetMs - 750) < 1e-9);
        // A stack (notes on one lane at one time, each in the file) of more
        // notes than a block (65,536) goes into a JSON a block at a time,
        // every note of it there, the JSON whole.
        {
            Chart big;
            big.keys = 4;
            Note a;
            a.time = 0;
            a.lane = 1;
            a.side = 1;
            big.notes.push_back(a);
            big.setCount(big.notes.back(), Count(200000));
            Note b;
            b.time = 500;
            b.lane = 2;
            b.side = 0;
            big.notes.push_back(b);
            big.finalize(120);
            SCHECK(writeGhn(str(base / "big.ghn"), big, err));  // 200,000 notes on one lane at once: each one in the file
            SCHECK(convertChart(str(base / "big.ghn"), str(base / "big.json"), err, &ci) && ci.notes == Count(200001));
            Chart bj;
            SCHECK(loadChartFile(str(base / "big.json"), "Normal", bj, err) && bj.playerNotes == Count(200000) &&
                   bj.opponentNotes == Count(1));
        }
    }
    fs::remove_all(base);
}

// A MIDI file of named tracks, 96 ticks a beat at 150 BPM: each note
// (tick, pitch) a sixth of a beat long.
std::string makeMidiTracks(const std::vector<std::pair<std::string, std::vector<std::pair<uint32_t, uint8_t>>>>& tracks) {
    auto vlq = [](std::string& o, uint32_t v) {
        char tmp[5];
        int k = 0;
        tmp[k++] = char(v & 0x7F);
        while (v >>= 7) tmp[k++] = char(0x80 | (v & 0x7F));
        while (k) o += tmp[--k];
    };
    std::string mid = std::string("MThd\0\0\0\x06\0\x01\0", 11) + char(tracks.size()) + std::string("\0", 1) + char(96);
    for (size_t t = 0; t < tracks.size(); ++t) {
        std::string trk;
        if (t == 0) { vlq(trk, 0); trk += "\xFF\x51\x03"; trk += char(0x06); trk += char(0x1A); trk += char(0x80); }  // 150 BPM
        vlq(trk, 0);
        trk += "\xFF\x03";
        trk += char(tracks[t].first.size());
        trk += tracks[t].first;
        uint32_t at = 0;
        for (const auto& [tick, pitch] : tracks[t].second) {
            vlq(trk, tick - at); trk += "\x90"; trk += char(pitch); trk += char(100);
            vlq(trk, 16); trk += "\x80"; trk += char(pitch); trk += char(64);
            at = tick + 16;
        }
        vlq(trk, 0);
        trk += "\xFF\x2F";
        trk += char(0);
        mid += "MTrk";
        for (int sh = 24; sh >= 0; sh -= 8) mid += char((trk.size() >> sh) & 0xFF);
        mid += trk;
    }
    return mid;
}

// SNIFF on the main menu: FL Studio projects and MIDI files, every channel
// with a role of its own (sniff.hpp).
void testSniffScreen() {
    const fs::path base = fs::temp_directory_path() / "gh_sniff_screen";
    fs::remove_all(base);
    put(base / "chart.flp", makeFlp());
    put(base / "song.flp", makeFl26Song(true));
    std::string err;
    auto sameNotes = [](const Chart& a, const Chart& b) {
        if (a.notes.size() != b.notes.size() || !(a.playerNotes == b.playerNotes) || !(a.opponentNotes == b.opponentNotes)) return false;
        for (const Note& n : b.notes) {
            bool found = false;
            for (const Note& m : a.notes)
                found = found || (std::fabs(m.time - n.time) < 1e-6 && m.side == n.side && m.lane == n.lane &&
                                  std::fabs(m.length - n.length) < 1e-3 && (m.flags & kFlagAlt) == (n.flags & kFlagAlt) &&
                                  a.countOf(m) == b.countOf(n));
            if (!found) return false;
        }
        return true;
    };

    // A project of SNIFF charts: the FPC channel's pattern for the
    // difficulty, read with SNIFF's keys - the same chart as SNIFF's own.
    SniffSource s;
    SCHECK(sniffLoad(str(base / "chart.flp"), s, err, "Hard") && !s.midi && !s.streamed && s.pattern == 1 && s.project);
    SCHECK(s.channels.size() == 2 && s.channels[0].name == "FPC" && s.channels[1].name == "3x Osc");
    SCHECK(s.channels[0].role == SniffRole::Keys && s.channels[1].role == SniffRole::Off && s.channels[0].size() == 8 && s.channels[1].size() == 1);
    SCHECK(sniffPatterns(s) == std::vector<int>({kFlpWholeSong, 1, 2, 3}) && sniffPatternLabel(s, 1) == "Hard" &&
           sniffPatternLabel(s, kFlpWholeSong) == "Whole song" && s.lengthBeats() == 12);
    FlpProject p;
    Chart ref;
    SCHECK(readFlp(makeFlp(), p, err) && flpToChart(p, 1, ref, err));
    Chart c;
    SniffInfo info;
    SCHECK(sniffToChart({s}, {}, c, err, &info) && sameNotes(c, ref));
    SCHECK(c.sections.size() == 3 && !c.sections[0].mustHit && c.sections[1].mustHit && c.sections[2].mustHit);
    SCHECK(info.cameraMarks == 2 && info.altMarks == 1 && info.skipped == 0 && !info.appended);
    SCHECK(std::fabs(c.speed - 3.0) < 1e-9 && std::fabs(c.bpmAt(0) - 150) < 1e-9 && !c.compressedSpam && !c.autoCharted);
    SniffSource easy;
    SCHECK(sniffLoad(str(base / "chart.flp"), easy, err, "easy") && easy.pattern == 2);

    // Another channel as the opponent's: its key's place in C, C#, D, D#
    // (60: left), 100 ticks in (416.67 ms at 96 a beat and 150 BPM); ALT on it.
    SniffSource r = s;
    r.channels[1].role = SniffRole::Opponent;
    r.channels[1].alt = true;
    Chart c2;
    SCHECK(sniffToChart({r}, {}, c2, err) && c2.opponentNotes == ref.opponentNotes + Count(1) && c2.playerNotes == ref.playerNotes);
    bool found = false;
    for (const Note& n : c2.notes) found = found || (n.side == 0 && n.lane == 0 && std::fabs(n.time - 12500.0 / 30) < 1e-6 && (n.flags & kFlagAlt));
    SCHECK(found);
    // Off everywhere: no chart.
    r.channels[0].role = r.channels[1].role = SniffRole::Off;
    SCHECK(!sniffToChart({r}, {}, c2, err) && !err.empty());

    // The whole song, patterns one after another (no playlist), the roles
    // kept: pattern 2's D3 a player's up at 12 beats, of pattern 3 only its
    // C4 (an opponent's left, 19 beats in), its six other keys left out.
    SniffSource w = s;
    sniffUsePattern(w, kFlpWholeSong);
    SCHECK(w.pattern == kFlpWholeSong && w.channels.size() == 2 && w.channels[0].role == SniffRole::Keys && w.channels[1].role == SniffRole::Off);
    Chart wc;
    SniffInfo wi;
    SCHECK(sniffToChart({w}, {}, wc, err, &wi) && wc.notes.size() == 7 && wi.skipped == 6);
    bool up = false, left = false;
    for (const Note& n : wc.notes) {
        up = up || (n.side == 1 && n.lane == 2 && std::fabs(n.time - 4800) < 1e-6);
        left = left || (n.side == 0 && n.lane == 0 && std::fabs(n.time - 7600) < 1e-6);
    }
    SCHECK(up && left);
    // A project too big to keep, read as it converts, takes SNIFF's camera
    // and alt marks as well: the same notes (A#3's alt on the player's down
    // in the third section), sections and camera as the kept reading.
    {
        FlpSongOptions o;
        o.keyChannels = {0};
        o.offChannels = {1};
        o.altByName = false;
        FlpSongStats st;
        Chart k;
        SCHECK(flpSongToChart(str(base / "chart.flp"), k, err, o, &st) && sameNotes(wc, k) && st.cameraMarks == 2 && st.altMarks == 1 &&
               wi.cameraMarks == 2 && wi.altMarks == 1);
        SCHECK(k.sections.size() == wc.sections.size() && k.sections.size() == 5 && k.focus.size() == wc.focus.size());
        bool same = true;
        for (size_t i = 0; i < k.sections.size() && i < wc.sections.size(); ++i)
            same = same && k.sections[i].mustHit == wc.sections[i].mustHit && k.sections[i].alt == wc.sections[i].alt;
        bool altDown = false;
        for (const Note& n : k.notes) altDown = altDown || (n.side == 1 && n.lane == 1 && std::fabs(n.time - 3200) < 1e-6 && (n.flags & kFlagAlt));
        SCHECK(same && altDown && !k.sections[0].mustHit && k.sections[1].mustHit && k.sections[4].mustHit);
    }

    // A song arranged on the playlist, by instrument: Boyfriend and its
    // (Alt) twin the player's, Dad the opponent's - the whole-song
    // conversion's chart, note for note; and the sides swapped.
    SniffSource song;
    SCHECK(sniffLoad(str(base / "song.flp"), song, err) && song.pattern == kFlpWholeSong && song.channels.size() == 3);
    SCHECK(song.channels[0].role == SniffRole::Player && !song.channels[0].alt && song.channels[1].role == SniffRole::Player &&
           song.channels[1].alt && song.channels[2].role == SniffRole::Opponent && song.channels[2].name == "Dad");
    Chart a, b;
    SCHECK(sniffToChart({song}, {}, a, err) && flpSongToChart(str(base / "song.flp"), b, err) && sameNotes(a, b));
    SCHECK(a.sections.size() == b.sections.size() && a.sections.size() == 3 && a.sections[0].mustHit && !a.sections[2].mustHit);
    song.channels[0].role = song.channels[1].role = SniffRole::Opponent;
    song.channels[2].role = SniffRole::Player;
    FlpSongOptions so;
    so.playerChannels = {2};
    so.opponentChannels = {0, 1};
    SCHECK(sniffToChart({song}, {}, a, err) && flpSongToChart(str(base / "song.flp"), b, err, so) && sameNotes(a, b) &&
           a.playerNotes == Count(3) && a.opponentNotes == Count(8));

    // The streamed reading (projects too big to keep) takes the same rack:
    // channels left out, read with SNIFF's keys, alt only where asked.
    {
        FlpSongOptions o;
        o.offChannels = {2};
        o.keyChannels = {0};  // 48 and 49: the player's left and down, 63 the opponent's right
        o.altByName = false;
        o.altChannels = {0};
        FlpSongStats st;
        Chart k;
        SCHECK(flpSongToChart(str(base / "song.flp"), k, err, o, &st) && st.rack.size() == 3);
        SCHECK(st.rack.size() == 3 && st.rack[1].name == "Boyfriend (Alt)" && st.rack[1].alt && st.rack[2].side == 0 &&
               st.rack[0].records == 5);
        bool keysOk = true;
        for (const Note& n : k.notes) {
            if (n.side == 0) keysOk = keysOk && n.lane == 3 && (n.flags & kFlagAlt);  // 63: the opponent's right, its channel alt
        }
        SCHECK(keysOk && k.opponentNotes == Count(2) && k.playerNotes == Count(3 + 2 + 1));  // 3x48 + 50 twice (Alt channel, its alt off)
        std::atomic<bool> stop{true};
        o.stop = &stop;
        SCHECK(!flpSongToChart(str(base / "song.flp"), k, err, o) && err == "stopped");
        SniffSource big;
        big.streamed = true;
        sniffStreamedRack(big, st.rack);
        SCHECK(big.channels.size() == 3 && big.channels[2].role == SniffRole::Opponent && big.channels[1].alt && big.channels[0].records == 5);
    }
    // The streamed reading follows the tempo lane's changes too, not its
    // first BPM alone: the kept reading's notes, holds and sections (75 BPM
    // from the second bar: beat 8 at 1600 + 4 x 800 ms).
    {
        SniffSource fresh;
        SCHECK(sniffLoad(str(base / "song.flp"), fresh, err));
        SniffOptions tp;
        tp.tempo = {{0, 150, 0}, {1600, 75, 0}};
        FlpSongOptions fo;
        fo.bpm = 150;
        fo.tempo = tp.tempo;
        Chart kept, streamed;
        SCHECK(sniffToChart({fresh}, tp, kept, err) && flpSongToChart(str(base / "song.flp"), streamed, err, fo) && sameNotes(kept, streamed));
        SCHECK(streamed.tempo.size() == 2 && std::fabs(streamed.bpmAt(2000) - 75) < 1e-9 && streamed.sections.size() == kept.sections.size() &&
               streamed.sections.size() == 3 && std::fabs(streamed.sections[2].timeMs - 4800) < 1e-6 &&
               std::fabs(streamed.sections[2].bpm - 75) < 1e-9);
        bool slowed = false;
        for (const Note& n : streamed.notes) slowed = slowed || (n.side == 0 && n.lane == 2 && std::fabs(n.time - 4800) < 1e-6);
        SCHECK(slowed);
    }
    // A playlist of audio clips alone plays no notes: the screen reads the
    // project's first pattern (P changes it), not every pattern one after another.
    {
        put(base / "audio.flp", makeFl26Song(true, true));
        SniffSource au;
        SCHECK(sniffLoad(str(base / "audio.flp"), au, err) && au.pattern == 1 && au.channels.size() == 3 &&
               sniffPatternLabel(au, kFlpWholeSong) == "Whole song (playlist)");
        SniffSource whole = au;
        sniffUsePattern(whole, kFlpWholeSong);
        SCHECK(whole.channels.empty());
        // No playlist, a channel left out: the patterns stay where they play, as the streamed reading has them.
        put(base / "two.flp", makeFlpTwoPatterns());
        SniffSource two;
        SCHECK(sniffLoad(str(base / "two.flp"), two, err) && two.pattern == kFlpWholeSong && two.channels.size() == 2);
        two.channels[1].role = SniffRole::Off;
        Chart t;
        SCHECK(sniffToChart({two}, {}, t, err) && t.notes.size() == 2 && std::fabs(t.notes.back().time - 3200) < 1e-6);
    }

    // Several files: overlaid (the same song twice: its notes on one
    // another) or one after another (the second three bars on).
    {
        SniffSource s1 = s, s2 = s;
        s2.name = "chart-2.flp";
        Chart o;
        SniffInfo oi;
        SCHECK(sniffToChart({s1, s2}, {}, o, err, &oi) && !oi.appended && o.playerNotes == Count(6) && o.opponentNotes == Count(4) &&
               o.notes.size() == 5);
        SniffOptions ap;
        ap.layout = 2;
        SCHECK(sniffToChart({s1, s2}, ap, o, err, &oi) && oi.appended && oi.startBeat.size() == 2 && oi.startBeat[1] == 12 &&
               o.notes.size() == 10 && o.sections.size() == 6);
        SCHECK(o.sections.size() == 6 && !o.sections[3].mustHit && o.sections[4].mustHit && std::fabs(o.notes.back().time - 8000) < 1e-6);
    }

    // The tempo lane: 300 BPM from the second bar - tick 480 (beat 5) a bar
    // at 150 and a beat at 300 in; the speed as set.
    {
        SniffOptions tp;
        tp.tempo = {{0, 150, 0}, {1600, 300, 0}};
        tp.speed = 2.5;
        Chart t;
        SCHECK(sniffToChart({s}, tp, t, err) && t.tempo.size() == 2 && std::fabs(t.speed - 2.5) < 1e-9);
        bool at = false;
        for (const Note& n : t.notes) at = at || (n.side == 1 && n.lane == 3 && std::fabs(n.time - 1800) < 1e-6);
        SCHECK(at && t.sections.size() == 3 && std::fabs(t.sections[2].bpm - 300) < 1e-9 && std::fabs(t.sections[2].timeMs - 2400) < 1e-6);
        // Psych's JSON keeps the change at its section.
        SCHECK(writeSniffJson(str(base / "tempo.json"), t, err));
        Chart back;
        SCHECK(loadChartFile(str(base / "tempo.json"), "normal", back, err) && sameNotes(back, t));
    }

    // Psych's JSON (what SNIFF writes), read back as the same chart; the
    // camera's side in each section.
    SCHECK(writeSniffJson(str(base / "out.json"), c, err));
    Chart back;
    SCHECK(loadChartFile(str(base / "out.json"), "hard", back, err) && sameNotes(back, c));
    SCHECK(back.sections.size() == 3 && !back.sections[0].mustHit && back.sections[1].mustHit && std::fabs(back.speed - 3.0) < 1e-9);
    std::string text;
    SCHECK(readTextFile(str(base / "out.json"), text) && text.find("\"player1\": \"bf\"") != std::string::npos &&
           text.find("\"Alt Animation\"") != std::string::npos && text.find("\"mustHitSection\": false") != std::string::npos);
    // .ghc and .ghn hold it too.
    Chart viaGhc, viaGhn;
    SCHECK(writeChartAsGhc(str(base / "out.ghc"), c, err) && loadChartFile(str(base / "out.ghc"), "hard", viaGhc, err) && sameNotes(viaGhc, c));
    SCHECK(writeGhn(str(base / "out.ghn"), c, err) && loadChartFile(str(base / "out.ghn"), "hard", viaGhn, err) && sameNotes(viaGhn, c));

    // MIDI: each track a channel of the rack, named as the track - by
    // instrument when its notes are not SNIFF's keys (the first the
    // player's, the next the opponent's), SNIFF KEYS when they all are.
    {
        put(base / "duet.mid", makeMidiTracks({{"Bf", {{0, 65}, {96, 66}}}, {"Dad", {{192, 70}}}}));
        SniffSource m;
        SCHECK(sniffLoad(str(base / "duet.mid"), m, err) && m.midi && m.channels.size() == 2 && m.channels[0].name == "Bf" &&
               m.channels[1].name == "Dad" && m.channels[0].role == SniffRole::Player && m.channels[1].role == SniffRole::Opponent);
        Chart mc;
        SCHECK(sniffToChart({m}, {}, mc, err) && mc.notes.size() == 3 && mc.playerNotes == Count(2) && mc.opponentNotes == Count(1));
        SCHECK(mc.notes.size() == 3 && mc.notes[0].lane == 1 && mc.notes[1].lane == 2 && mc.notes[2].side == 0 && mc.notes[2].lane == 2 &&
               std::fabs(mc.notes[2].time - 800) < 1e-6);
        put(base / "keys.mid", makeMidiTracks({{"Chart", {{0, 48}}}, {"More", {{96, 60}, {200, 53}}}}));
        SniffSource k;
        SCHECK(sniffLoad(str(base / "keys.mid"), k, err) && k.channels.size() == 2 && k.channels[0].role == SniffRole::Keys &&
               k.channels[1].role == SniffRole::Keys);
        Chart kc;
        SCHECK(sniffToChart({k}, {}, kc, err) && kc.notes.size() == 2 && kc.playerNotes == Count(1) && kc.opponentNotes == Count(1));
        // Read as before for everything else: one channel.
        FlpProject one;
        std::string bytes;
        SCHECK(readTextFile(str(base / "duet.mid"), bytes) && readMidi(bytes, one, err) && one.channels.size() == 1 &&
               one.patterns.size() == 1 && one.patterns[0].notes.size() == 3);
    }
    SniffSource missing;
    SCHECK(!sniffLoad(str(base / "missing.flp"), missing, err) && !err.empty());
    fs::remove_all(base);
}

namespace {
struct ScanCase { const char* name; void (*run)(); };
const ScanCase scanCases[] = {
    {"testBinaryChartsInMods", &testBinaryChartsInMods},
    {"testOldChartsPastGhx", &testOldChartsPastGhx},
    {"testFlStudio", &testFlStudio},
    {"testSniffScreen", &testSniffScreen},
    {"testFlpSong", &testFlpSong},
    {"testFlpWholeSong", &testFlpWholeSong},
    {"testFlpCount", &testFlpCount},
    {"testLzmaAndThreadripper", &testLzmaAndThreadripper},
    {"testLanguages", &testLanguages},
    {"testPulseForgeStyle", &testPulseForgeStyle},
    {"testMaxNotesCharts", &testMaxNotesCharts},
    {"testCompressedJson", &testCompressedJson},
    {"testPulseForgeCharts", &testPulseForgeCharts},
    {"testSongIcons", &testSongIcons},
    {"testIutkCharts", &testIutkCharts},
    {"testRaidCharts", &testRaidCharts},
    {"testGhnCharts", &testGhnCharts},
    {"testJsonMerge", &testJsonMerge},
    {"testThrCharts", &testThrCharts},
    {"testAutoChartFiles", &testAutoChartFiles},
    {"testAudioSeconds", &testAudioSeconds},
    {"testModLayouts", &testModLayouts},
    {"testModsList", &testModsList},
};
}
bool runScanTest(const char* name) {
    for(const auto& item:scanCases)if(std::string_view(name)==item.name){
        std::printf("Running scan test: %s\n",item.name);
        item.run();return true;
    }
    return false;
}
void runScanTests() {
    for(const auto& item:scanCases){std::printf("Running scan test: %s\n",item.name);item.run();}
}
