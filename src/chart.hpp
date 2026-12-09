// God's Hand of Principality and Demise. Copyright (c) 2026 deatuamae67-crypto.
// All rights reserved; see LICENSE. Forking is not allowed: contribute through issues.

// Chart model shared by built-in songs and imported FNF-style charts.
#pragma once

#include <cstdint>
#include <stdexcept>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "count.hpp"
#include "psych.hpp"

namespace json {class Document;struct Value;}

namespace gh {

enum NoteKind : uint8_t { kNormal = 0, kMine = 1 };
enum NoteFlag : uint8_t {
    kFlagNoAnim = 1,      // "No Animation"
    kFlagAlt = 2,         // "-alt" sing animation
    kFlagGF = 4,          // girlfriend sings it ("GF Sing", gfSection)
    kFlagHey = 8,         // "Hey!" note
    kFlagNoMissAnim = 16,
    kFlagIgnore = 32,     // passes without a miss (scripts: ignoreNote)
    kFlagBigCount = 64,   // counts for more notes than the note holds: Chart::bigCounts[count32()]
};

// 24 bytes, as charts hold millions of them.
struct Note {
    double time = 0;          // ms
    float length = 0;         // ms of sustain (0 = tap): exact to 1 ms for 4.6 hours
    uint16_t lane = 0;        // 0..keys-1 (up to 1023)
    uint8_t side : 1 = 0;     // 0 = opponent, 1 = player
    uint8_t kind : 7 = kNormal;
    uint8_t flags = 0;
    uint16_t type = 0;   // index into Chart::noteTypes (0 = default)
    // The notes of the file stacked here (same lane within 1 ms; a cell of an
    // iutk or God's Hand count chart): each one counts. Up to 4,294,967,295
    // in the note itself (stack, stackHi); more in Chart::bigCounts.
    uint16_t stack = 1;
    uint16_t stackHi = 0;
    uint32_t count32() const { return uint32_t(stack) | uint32_t(stackHi) << 16; }
    void setCount32(uint32_t c) {
        stack = uint16_t(c);
        stackHi = uint16_t(c >> 16);
    }
};
static_assert(sizeof(Note) == 24);

constexpr uint32_t kMaxStack = 0xFFFFFFFFu;  // in a note itself; more goes to Chart::bigCounts

struct TempoPoint { double timeMs = 0; double bpm = 120; double beat = 0; };
struct FocusPoint { double timeMs = 0; uint8_t side = 0; };
// A section of a legacy/Psych chart (Psych's SONG.notes[i]).
struct SectionInfo {
    double timeMs = 0;
    bool mustHit = true, gf = false, alt = false;
    double beats = 4, bpm = 0;  // length in beats, tempo in force (the chart editor keeps both)
    // The section's other keys in its JSON (JS Engine's crossFade...), as
    // JSON text ("\"crossFade\":true,..."): the chart editor writes them back.
    std::string extras;
};

// Immutable interpreted native section timeline. Implementations may keep
// their indices on disk and are shared by Chart copies and checkpoints.
class ChartSectionTimeline {
public:
    virtual ~ChartSectionTimeline()=default;
    virtual uint64_t size() const noexcept=0;
    virtual SectionInfo section(uint64_t index) const=0;
    virtual bool crossFade(uint64_t index) const=0;
    virtual int64_t at(double ms) const=0;
    virtual TempoPoint tempoAt(double ms) const=0;
    virtual TempoPoint tempoAtBeat(double beat) const=0;
};
struct Chart {
    std::string title;
    std::string difficulty;
    std::string opponent;  // character id (built-ins) or source name
    std::string player;
    std::string gf, stage;     // Psych scene fields (empty if absent)
    // Psych's note and splash skins for the song ("arrowSkin", "splashSkin":
    // pictures in images/, "" = the player's) and "disableNoteRGB" (Psych
    // 0.7: the notes and splashes keep their pictures' own colours).
    std::string arrowSkin, splashSkin;
    bool disableNoteRGB = false;
    // Psych 1.0's audio offset ("offset", ms): the chart's time is the audio's
    // plus this.
    double songOffsetMs = 0;
    // The song's other keys (Psych 1.0's gameOverChar, JS Engine's
    // songCredit, windowName...), each as JSON text: the chart editor writes
    // them back and edits them (issue #86).
    std::vector<std::pair<std::string, std::string>> songExtras;
    const std::string* extra(std::string_view key) const {
        for (const auto& [k, v] : songExtras)
            if (k == key) return &v;
        return nullptr;
    }
    std::vector<std::string> noteTypes{""};
    std::vector<psych::ChartEvent> events;  // sorted by time
    int keys = 4;  // 1 to 1024 a side (the larger side's when they differ)
    // Leather Engine charts give each side its own key count ("keyCount" the
    // opponent's, "playerKeyCount" the player's): side 0 the opponent, side 1
    // the player; 0 = keys.
    int sideKeys[2] = {0, 0};
    int keysOf(int side) const { return sideKeys[side & 1] ? sideKeys[side & 1] : keys; }
    double speed = 2.0;        // FNF scroll speed (pixels/ms = 0.45 * speed)
    // Made by AutoChart (issue #36): played with the shame watermark, and
    // saved only as .ghac, which no other engine reads.
    bool autoCharted = false;
    // Compressed spam (issues #51 and #36): a note of the file stood for more
    // notes than itself - iutk's counts, .raid's stacks, or the counts of a
    // .ghn/.ghc/.ghb made before 2.5.0. WR mode does not play such a chart, and
    // God's Hand's formats and .thr do not take it (they list every note).
    // The game's own stacking of notes listed apart (one lane within 1 ms)
    // leaves it false.
    bool compressedSpam = false;
    bool preserveIndividualNotes = false; // GHX: never merge distinct physical records
    std::vector<Note> notes;   // sorted by time
    std::vector<TempoPoint> tempo;
    std::vector<FocusPoint> focus;
    std::vector<SectionInfo> sections;  // empty for V-Slice charts and built-in songs
    std::shared_ptr<const ChartSectionTimeline> sectionTimeline;
    bool timelineFocusMirrored=false;
    uint64_t sectionCount()const noexcept{return sectionTimeline?sectionTimeline->size():sections.size();}
    bool hasSections()const noexcept{return sectionCount()!=0;}
    SectionInfo sectionInfo(uint64_t i)const{
        if(sectionTimeline)return sectionTimeline->section(i);
        if(i>=sections.size())throw std::out_of_range("section index");
        return sections.at(static_cast<size_t>(i));
    }
    double lengthMs = 0;       // end of the last note
    Count playerNotes, opponentNotes;  // stacked notes included, exact at any size
    Count rawNoteCount;  // notes in the file, before stacked notes were merged
    // Counts too large for a note (kFlagBigCount), of any size, every
    // different one kept once.
    CountTable bigCounts;
    Count countOf(const Note& n) const {
        if (!(n.flags & kFlagBigCount)) return Count(n.count32() ? n.count32() : 1);
        return n.count32() < bigCounts.size() ? bigCounts[n.count32()] : Count(1);
    }
    void addCountOf(const Note& n, Count& sum) const {  // sum += countOf(n), with no copy of a big count
        if (!(n.flags & kFlagBigCount)) sum += Count(n.count32() ? n.count32() : 1);
        else if (n.count32() < bigCounts.size()) sum += bigCounts[n.count32()];
        else sum += Count(1);
    }
    void setCount(Note& n, const Count& c);  // in the note when it fits, else in bigCounts
    void setBigCount(Note& n, uint32_t index) {  // bigCounts[index], already in the table
        n.flags = uint8_t(n.flags | kFlagBigCount);
        n.setCount32(index);
    }

    double bpmAt(double ms) const;
    double beatAt(double ms) const;
    double msAtBeat(double beat) const;
    // Beats since the tempo change in force at `ms` (where JS Engine counts a
    // note's beat division from).
    double beatsSinceTempoChange(double ms) const;
    double stepMs(double ms) const { return 15000.0 / bpmAt(ms); }
    int focusAt(double ms) const;  // side the camera should follow
    int64_t sectionAt(double ms) const;  // index into sections (-1: before the first, or none)

    // Sorts notes, removes stacked duplicates, fills tempo beats and stats.
    void finalize(double baseBpm);
    // Each note of the chart counts once (compressed spam played as its notes
    // are listed: WR mode and Remove note multipliers, issues #58 and #68).
    void countEachOnce();
    void mirror();  // swap player/opponent (play as the opponent)
    uint16_t typeIndex(const std::string& name);
};

// Parses an FNF-family chart: legacy/Psych 0.x ("song.notes[].sectionNotes"),
// Psych 1.0 ("format": "psych_v1"), or V-Slice ("notes": {diff: [...]}) when
// metadataJson (the -metadata.json text) is given.
// extraKeys = false plays every chart with 4 keys (lane = value % 4), like
// Psych and JS Engine; the chart editor always keeps the chart's own keys.
bool parseChart(std::string_view json, const std::string& difficulty, Chart& out, std::string& err,
                std::string_view vsliceMetadata = {}, bool extraKeys = true);

bool readTextFile(const std::string& path, std::string& out);

// A note's type by name, as charts give it: its index in the chart's types,
// and what it does (mines for "Hurt Note" and the like, alt, GF, Hey!...).
void applyNoteType(std::string_view type, Note& n, Chart& c);

// Common Psych section timing/flags/extra-field interpretation.
void appendPsychSectionMetadata(const json::Document&,const json::Value&,Chart&,double& secStart,double& curBpm);
struct StreamedNotes;
bool parseChartStreamed(std::string_view skeleton, const StreamedNotes& notes, const std::string& difficulty, Chart& out,
                        std::string& err, bool extraKeys = true);

}  // namespace gh
