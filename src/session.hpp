// God's Hand of Principality and Demise. Copyright (c) 2026 deatuamae67-crypto.
// All rights reserved; see LICENSE. Forking is not allowed: contribute through issues.

// Gameplay rules: judgement, scoring, health, holds and misses.
// Pure logic, no rendering or audio, so it is deterministic and testable.
#pragma once

#include <algorithm>
#include <array>
#include <bitset>
#include <cstdint>
#include <functional>
#include <string>
#include <stdexcept>
#include <vector>

#include "chart.hpp"
#include "keys.hpp"

namespace gh {

enum Rating : uint8_t { kDivine = 0, kGrace, kMortal, kSinful, kRatingCount };

struct RatingInfo {
    const char* name;
    double windowMs;  // real-time window (scaled by playback rate in song time)
    int score;
    double accuracy;
    double health;
};
const RatingInfo& ratingInfo(Rating r);
constexpr double kMissWindowMs = 166.0;

enum NoteState : uint8_t { kPending = 0, kHit, kMissed, kHolding, kHeldDone, kDropped, kMineHit, kMinePassed };

struct LaneNote {
    double t = 0;
    double len = 0;
    uint64_t id = 0;     // stable physical ordinal in paged GHX; chart index otherwise
    // The notes of the file it stands for (stacked ones); with kFlagBigCount
    // in flags, an index into the session's big counts instead.
    uint32_t stack = 1;
    uint16_t type = 0;
    uint8_t kind = kNormal;
    uint8_t flags = 0;
    uint8_t state = kPending;
    // Drawn on screen once at least (H-Slice's spawned notes): one played
    // without it was skipped (left out to keep a spam chart fast).
    uint8_t seen = 0;
};

struct GameEvent {
    enum Type : uint8_t { PlayerHit, PlayerMiss, PlayerMine, GhostMiss, HoldDrop, HoldDone, OpponentHit } type;
    uint16_t lane = 0;
    Rating rating = kDivine;
    double time = 0;     // note time (ms)
    double errMs = 0;    // real-time error (negative = early)
    double length = 0;   // sustain length (ms)
    uint8_t flags = 0;
    uint16_t noteType = 0;
    uint64_t id = 0;
    uint32_t stack = 1;  // the notes hit at once (a stack): each one's hitsound sounds
};

using LaneMask = std::bitset<kMaxKeys>;  // one bit per lane

struct SessionConfig {
    // Lanes the bot always plays for the player: lanes with no key (a chart of
    // more keys than the keyboard has).
    LaneMask keylessLanes;
    bool ghostTapping = true;
    bool botplay = false;
    bool practice = false;
    double rate = 1.0;  // playback rate; windows are constant in real time
    // Psych's Sick!, Good and Bad hit windows and its Safe Frames window (the
    // furthest a note can be hit, 10 frames = 166.7 ms), in real-time ms; and
    // its Rating Offset (positive: you have to hit later to be on time).
    double windows[kRatingCount] = {45.0, 90.0, 135.0, kMissWindowMs};
    double ratingOffset = 0;
    // JS Engine's More Spammable Inputs (issue #65): a key pressed with more
    // than two of its lane's notes in reach hits all of them, not the first.
    bool ezSpam = false;
    // JS Engine's health drain (issues #59 and #65): each note the opponent
    // hits takes `drain` health (times its note multiplier) while the health
    // is above drainFloor (times it too); drainAlways: whatever the health
    // (Opponent Health Drain in practice). Negative gives health.
    double drain = 0, drainFloor = 0.1;
    bool drainAlways = false;
};

class Session {
public:
    void init(const Chart& chart, const SessionConfig& cfg);
    void initPaged(const Chart& metadata,const SessionConfig& cfg,const Count& player,const Count& opponent);
    void appendPaged(const Note& note,uint64_t physicalId);
    void finishPagedInput();
    void compactPaged(double cutoff);
    size_t pagedResidentNotes() const { return pagedResident_; }
    void press(int lane, double songMs);
    void release(int lane, double songMs);
    void update(double songMs);
    using EventVisitor=std::function<void(const GameEvent&)>;
    // Paged diagnostic path only: receives the exact ordered frame events
    // synchronously, without retaining them. Visitor must not mutate Session.
    // If it throws, the partially processed frame must be discarded.
    void updateStreaming(double songMs,const EventVisitor& visitor);
    // Notes from `songMs` on can be played again (JS Engine loopTheSong); stats stay.
    void rewindTo(double songMs);
    // Starting from `songMs` (the chart editor's preview, Psych's playtest
    // from here): the notes before it are passed by, unjudged.
    void skipTo(double songMs);

    // Accessors used for rendering.
    int keys() const { return keys_; }
    const std::vector<LaneNote>& lane(int side, int lane) const { return lanes_[side][lane]; }
    // Visibility alone cannot invalidate the per-group sustain endpoints.
    void markRendered(int side, int lane, size_t index) { lanes_[side][lane][index].seen = 1; }
    std::vector<LaneNote>& laneMut(int side, int lane) {
        // A mutable reference could change timestamps/lengths. Conservatively
        // disable endpoint skipping for this lane until a new session.
        endpointIndexInvalid_[side][lane]=true;
        return lanes_[side][lane];
    }
    // Skip groups whose maximum endpoint is strictly before from. Never
    // changes lane state or order; index==size() is a valid result.
    size_t nextOverlapCandidate(int side,int lane,size_t index,double from) const;
    double maxSustain(int side, int lane) const { return maxSus_[side][lane]; }
    bool isHolding(int side, int lane) const { return activeHold_[side][lane] >= 0; }
    long long activeHold(int side, int lane) const { return activeHold_[side][lane]; }
    void setBotplay(bool b) { cfg_.botplay = b; }
    // Lanes the bot plays for the player (JS Engine bot energy), one bit per lane.
    void setAutoLanes(const LaneMask& mask) { autoLanes_ = mask; }
    // Each player/opponent hit counts this many notes (JS Engine "Change Note Multiplier").
    void setNoteMultiplier(int side, long long m) { if(paged_ && m!=1) throw std::runtime_error("multipliers forbidden in paged GHX"); mult_[side & 1] = std::max(1LL, m); }
    long long noteMultiplier(int side) const { return mult_[side & 1]; }
    void setPractice(bool b) { cfg_.practice = b; }
    // The opponent's drain, when its character changes (Change Character).
    void setDrain(double perHit, double floor, bool always) {
        cfg_.drain = perHit;
        cfg_.drainFloor = floor;
        cfg_.drainAlways = always;
    }
    bool botplay() const { return cfg_.botplay; }
    bool keyHeld(int lane) const { return held_[lane]; }

    std::vector<GameEvent> events;  // consumed (cleared) by the caller

    // Stats. Every note of the file counts, stacked ones included, exactly:
    // 256-bit counts (iutk and God's Hand count charts hold notes by the
    // trillion and far beyond).
    ScoreCount score;
    Count combo, maxCombo, misses;
    std::array<Count, kRatingCount> counts{};
    Count opponentHits;
    double health = 1.0;     // 0..maxHealth
    double maxHealth = 2.0;  // JS Engine's changeMaxHealth: health can go past Psych's 2
    void setHealth(double v) { health = 0; addHealth(v); }
    bool dead = false;
    Count judged() const;
    double accuracy() const;   // 0..1 (1 when nothing judged)
    std::string rank() const;  // S+, S, A, B, C, D
    std::string clearLabel() const;
    struct HitError { float t, err; };
    std::vector<HitError> hitErrors;
    Count totalPlayerNotes, totalOpponentNotes;  // every note of the file, stacked ones included
    Count countOf(const LaneNote& n) const {
        if (!(n.flags & kFlagBigCount)) return Count(n.stack ? n.stack : 1);
        return n.stack < bigCounts_.size() ? bigCounts_[n.stack] : Count(1);
    }
    // countOf(n) with no copy of a big count: small counts go in small.
    const Count& countRef(const LaneNote& n, Count& small) const {
        if ((n.flags & kFlagBigCount) && n.stack < bigCounts_.size()) return bigCounts_[n.stack];
        small = Count((n.flags & kFlagBigCount) || !n.stack ? 1 : n.stack);
        return small;
    }
    bool allResolved() const;
    // H-Slice's and JS Engine's rendered notes (issue #104): a side's notes
    // spawned and not yet played - each lane's from its first unplayed note
    // up to toMs (song time), and the holds still running - every note of a
    // stack, times the side's note multiplier.
    Count pendingUntil(int side, double toMs) const;
    // The notes hit since the last call that were never drawn (seen), every
    // note of a stack, times the note multiplier: H-Slice's skipped notes.
    Count takeSkipped() {
        Count c = std::move(skipped_);
        skipped_ = Count();
        return c;
    }

private:
    void updateImpl(double songMs,const EventVisitor* visitor);
    void emit(const GameEvent& event,const EventVisitor* visitor=nullptr);
    void hitNote(int lane, size_t idx, double songMs, bool bot,const EventVisitor* visitor=nullptr);
    void addHealth(double v);
    void missNote(int lane, size_t idx,const EventVisitor* visitor=nullptr);
    // A hold starting while another runs in its lane (a note on a key whose
    // sustain is still going, issue #36): both go on to their own ends. The
    // one that ends later is the lane's active hold, the other runs in the
    // background (bgHolds_), so the active one covers every hold of the lane.
    void startHold(int side, int lane, size_t idx, double songMs,const EventVisitor* visitor=nullptr);
    void finishHold(int side, int lane, size_t idx,const EventVisitor* visitor=nullptr);
    void letGo(int lane, size_t idx, double songMs);  // the player's key up on a hold
    struct BgHold {
        uint8_t side;
        uint16_t lane;
        size_t idx; // native lane-local vector index, not a physical note ID
    };
    std::vector<BgHold> bgHolds_;

    bool paged_=false, pagedInputComplete_=true;
    size_t pagedResident_=0;
    SessionConfig cfg_;
    int keys_ = 4;
    std::vector<LaneNote> lanes_[2][kMaxKeys];
    size_t cursor_[2][kMaxKeys]{};
    long long activeHold_[2][kMaxKeys];
    double maxSus_[2][kMaxKeys]{};
    static constexpr size_t kEndpointGroup=256;
    std::vector<double> endpointMax_[2][kMaxKeys];
    bool endpointIndexInvalid_[2][kMaxKeys]{};
    void rebuildEndpointIndex(int side,int lane);
    bool held_[kMaxKeys]{};
    double lastMs_ = -1e18;
    LaneMask autoLanes_;
    bool botLane(int lane) const { return autoLanes_[size_t(lane)] || cfg_.keylessLanes[size_t(lane)]; }
    long long mult_[2] = {1, 1};
    std::vector<Count> bigCounts_;  // the chart's counts too large for a note
    // Each lane's counts before every kSumStep-th note (sums_[s][l][b]: notes
    // [0, b * kSumStep)), so pendingUntil adds up any number of notes in a
    // few steps.
    static constexpr size_t kSumStep = 256;
    std::vector<Count> sums_[2][kMaxKeys];
    Count countsIn(int side, int lane, size_t from, size_t to) const;  // notes [from, to), each state
    void addNoteTo(CountTally& t, const LaneNote& n) const {  // the notes of the file n stands for
        if (!(n.flags & kFlagBigCount)) t.add(n.stack ? n.stack : 1);
        else if (n.stack < bigCounts_.size()) t.addBig(bigCounts_[n.stack]);
        else t.add(1);
    }
    Count skipped_;
    void hitUnseen(const LaneNote& n, const Count& k) {
        if (!n.seen) skipped_ += k;
    }
    static constexpr size_t kMaxHitErrors = size_t(1) << 21;
    uint64_t errStride_ = 1, errTick_ = 0;
};

}  // namespace gh
