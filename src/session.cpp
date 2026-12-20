// God's Hand of Principality and Demise. Copyright (c) 2026 deatuamae67-crypto.
// All rights reserved; see LICENSE. Forking is not allowed: contribute through issues.

#include "session.hpp"

#include <algorithm>
#include <cmath>

namespace gh {

static const RatingInfo kRatings[kRatingCount] = {
    {"SICK!", 45.0, 350, 1.00, 0.023},
    {"GOOD", 90.0, 200, 0.70, 0.016},
    {"BAD", 135.0, 100, 0.35, 0.004},
    {"WACK", kMissWindowMs, 50, 0.00, -0.020},
};

const RatingInfo& ratingInfo(Rating r) { return kRatings[r < kRatingCount ? r : kSinful]; }

void Session::init(const Chart& chart, const SessionConfig& cfg) {
    paged_=false;pagedInputComplete_=true;pagedResident_=0;
    cfg_ = cfg;
    if (!(cfg_.rate > 0)) cfg_.rate = 1.0;
    for (double& w : cfg_.windows)
        if (!(w > 0)) w = 1.0;
    keys_ = chart.keys;
    for (int s = 0; s < 2; ++s)
        for (int l = 0; l < kMaxKeys; ++l) {
            lanes_[s][l].clear();
            sums_[s][l].clear();
            cursor_[s][l] = 0;
            activeHold_[s][l] = -1;
            maxSus_[s][l] = 0;
            endpointMax_[s][l].clear();endpointIndexInvalid_[s][l]=false;
        }
    for (bool& h : held_) h = false;
    bgHolds_.clear();
    totalPlayerNotes = totalOpponentNotes = Count();
    bigCounts_ = chart.bigCounts.values();  // the notes' indexes into it stay as they are
    CountTally totals[2];  // each big count once, times its notes (issue #123)
    for (size_t i = 0; i < chart.notes.size(); ++i) {
        const Note& n = chart.notes[i];
        if (n.lane >= keys_) continue;
        LaneNote ln;
        ln.type = n.type;
        ln.id = uint64_t(i);
        ln.t = n.time;
        ln.len = n.length;
        ln.kind = n.kind;
        ln.flags = n.flags;
        ln.stack = (n.flags & kFlagBigCount) ? n.count32() : std::max<uint32_t>(1, n.count32());
        lanes_[n.side][n.lane].push_back(ln);
        maxSus_[n.side][n.lane] = std::max(maxSus_[n.side][n.lane], double(n.length));
        if (n.kind == kNormal) {
            CountTally& t = totals[n.side == 1 ? 1 : 0];
            if (!(n.flags & kFlagBigCount)) t.add(n.count32() ? n.count32() : 1);
            else if (n.count32() < bigCounts_.size()) t.addBig(bigCounts_[n.count32()]);
            else t.add(1);
        }
    }
    totals[0].addTo(totalOpponentNotes);
    totals[1].addTo(totalPlayerNotes);
    // The lanes' running counts every kSumStep notes, for pendingUntil.
    for (int s = 0; s < 2; ++s)
        for (int l = 0; l < keys_; ++l) {
            const std::vector<LaneNote>& v = lanes_[s][l];
            if (v.size() < 2 * kSumStep) continue;  // added up note by note
            std::vector<Count>& sums = sums_[s][l];
            sums.reserve(v.size() / kSumStep + 1);
            sums.emplace_back();
            for (size_t b = 0; b + kSumStep <= v.size(); b += kSumStep) {
                Count run = sums.back();
                run += countsIn(s, l, b, b + kSumStep);
                sums.push_back(std::move(run));
            }
        }
    skipped_ = Count();
    events.clear();
    score = ScoreCount();
    combo = maxCombo = misses = Count();
    opponentHits = Count();
    autoLanes_.reset();
    mult_[0] = mult_[1] = 1;
    counts.fill(Count());
    health = 1.0;
    dead = false;
    hitErrors.clear();
    hitErrors.reserve(size_t(std::min<uint64_t>(totalPlayerNotes.sat64(), kMaxHitErrors)));
    errStride_ = 1;
    errTick_ = 0;
    lastMs_ = -1e18;
}

void Session::addHealth(double v) {
    health = std::min(maxHealth, std::max(0.0, health + v));
    if (health <= 0.0 && !cfg_.practice && !cfg_.botplay) dead = true;
}

void Session::emit(const GameEvent& event,const EventVisitor* visitor){
    if(visitor)(*visitor)(event);else events.push_back(event);
}
void Session::hitNote(int lane, size_t idx, double songMs, bool bot,const EventVisitor* visitor) {
    std::vector<LaneNote>& v = lanes_[1][lane];
    LaneNote& n = v[idx];
    // Psych judges |strumTime - songPosition + ratingOffset| / playbackRate.
    const double err = bot ? 0.0 : (songMs - n.t - cfg_.ratingOffset) / cfg_.rate;
    Rating r = kSinful;
    for (int i = 0; i < kRatingCount; ++i)
        if (std::fabs(err) <= cfg_.windows[i]) { r = Rating(i); break; }

    // A note on a key whose sustain still runs leaves that sustain going.
    if (n.len > 0) {
        n.state = kHolding;
        startHold(1, lane, idx, songMs,visitor);
    } else {
        n.state = kHit;
    }

    // A stack of notes is one press but every note in it counts.
    const RatingInfo& info = kRatings[r];
    Count small, scaled;
    const Count& base = countRef(n, small);
    const Count& k = mult_[1] == 1 ? base : (scaled = base.times(uint64_t(mult_[1])));
    hitUnseen(n, k);
    score.addTimes(k, uint64_t(info.score));
    combo += k;
    if (maxCombo < combo) maxCombo = combo;
    counts[r] += k;
    addHealth(info.health);
    // Timing errors for the results graph: past kMaxHitErrors hits only every
    // other one is kept (then every fourth...), so memory stays bounded.
    if (++errTick_ >= errStride_) {
        errTick_ = 0;
        hitErrors.push_back({float(n.t), float(err)});
        if (hitErrors.size() >= kMaxHitErrors) {
            size_t w = 0;
            for (size_t i = 0; i < hitErrors.size(); i += 2) hitErrors[w++] = hitErrors[i];
            hitErrors.resize(w);
            errStride_ *= 2;
        }
    }
    GameEvent e{};
    e.type = GameEvent::PlayerHit;
    e.lane = uint16_t(lane);
    e.rating = r;
    e.time = n.t;
    e.errMs = err;
    e.length = n.len;
    e.flags = n.flags;
    e.noteType = n.type;
    e.id = n.id;
    e.stack = uint32_t(std::min<uint64_t>(base.sat64(), UINT32_MAX));
    emit(e,visitor);
}

void Session::missNote(int lane, size_t idx,const EventVisitor* visitor) {
    LaneNote& n = lanes_[1][lane][idx];
    n.state = kMissed;
    Count small;
    const Count& c = countRef(n, small);
    misses += c;
    combo = Count();
    score.subTimes(c, 10);
    addHealth(-0.0475);  // once per stack, like Psych removing the stacked duplicates
    GameEvent e{};
    e.type = GameEvent::PlayerMiss;
    e.lane = uint16_t(lane);
    e.time = n.t;
    e.flags = n.flags;
    e.noteType = n.type;
    e.id = n.id;
    e.stack = uint32_t(std::min<uint64_t>(c.sat64(), UINT32_MAX));
    emit(e,visitor);
}

void Session::press(int lane, double songMs) {
    if (lane < 0 || lane >= keys_) return;
    held_[lane] = true;
    if (cfg_.botplay || botLane(lane)) return;
    std::vector<LaneNote>& v = lanes_[1][lane];
    const double win = cfg_.windows[kSinful] * cfg_.rate;  // Safe Frames
    const double mineWin = cfg_.windows[kDivine] * cfg_.rate;
    long long best = -1, mine = -1;
    size_t reach = 0;  // More Spammable Inputs: the notes in reach, up to 3
    size_t first = cursor_[1][lane];
    if (paged_) {
        // GHX keeps each coincident note individually. Do not rescan a
        // judged prefix for every input before the next update. Pending
        // expired notes stay at the judgement cursor for the miss pass.
        while (first < v.size() && v[first].state != kPending) ++first;
        cursor_[1][lane] = first;
        const double lower = songMs - win;
        first = size_t(std::lower_bound(v.begin() + first, v.end(), lower,
            [](const LaneNote& n, double t) { return n.t < t; }) - v.begin());
    }
    for (size_t j = first; j < v.size() && v[j].t <= songMs + win; ++j) {
        const LaneNote& n = v[j];
        if (n.state != kPending || n.t < songMs - win) continue;
        if (n.kind == kMine) {
            if (mine < 0 && std::fabs(n.t - songMs) <= mineWin) mine = (long long)j;
            continue;
        }
        if (best < 0) best = (long long)j;
        if (!cfg_.ezSpam || ++reach > 2) break;
    }
    if (best >= 0 && reach > 2) {
        // JS Engine: more than two in reach, every one of them is hit.
        for (size_t j = size_t(best); j < v.size() && v[j].t <= songMs + win; ++j)
            if (v[j].state == kPending && v[j].kind != kMine && v[j].t >= songMs - win) hitNote(lane, j, songMs, false);
    } else if (best >= 0) {
        hitNote(lane, size_t(best), songMs, false);
    } else if (mine >= 0) {
        LaneNote& n = v[size_t(mine)];
        n.state = kMineHit;
        combo = Count();
        addHealth(-0.3);
        GameEvent e{};
        e.type = GameEvent::PlayerMine;
        e.lane = uint16_t(lane);
        e.time = n.t;
        e.noteType = n.type;
        e.id = n.id;
        events.push_back(e);
    } else if (!cfg_.ghostTapping) {
        ++misses;
        combo = Count();
        score.sub(10);
        addHealth(-0.04);
        GameEvent e{};
        e.type = GameEvent::GhostMiss;
        e.lane = uint16_t(lane);
        e.time = songMs;
        events.push_back(e);
    }
}

void Session::release(int lane, double songMs) {
    if (lane < 0 || lane >= keys_) return;
    held_[lane] = false;
    if (cfg_.botplay || botLane(lane)) return;
    // Stable linear compaction: retain the original event order while
    // avoiding a vector shift for every released overlapping sustain.
    size_t kept = 0;
    for (size_t i = 0; i < bgHolds_.size(); ++i) {
        const BgHold b = bgHolds_[i];
        if (b.side == 1 && b.lane == lane) {
            letGo(lane, b.idx, songMs);
        } else {
            bgHolds_[kept++] = b;
        }
    }
    bgHolds_.resize(kept);
    long long& h = activeHold_[1][lane];
    if (h < 0) return;
    const size_t idx = size_t(h);
    h = -1;
    letGo(lane, idx, songMs);
}

void Session::letGo(int lane, size_t idx, double songMs) {
    LaneNote& n = lanes_[1][lane][idx];
    if (n.state != kHolding) return;
    const double end = n.t + n.len;
    GameEvent e{};
    e.lane = uint16_t(lane);
    e.time = n.t;
    e.length = n.len;
    e.flags = n.flags;
    e.noteType = n.type;
    e.id = n.id;
    if (songMs < end - 120.0 * cfg_.rate) {
        n.state = kDropped;
        ++misses;
        combo = Count();
        addHealth(-0.0475);
        e.type = GameEvent::HoldDrop;
    } else {
        n.state = kHeldDone;
        e.type = GameEvent::HoldDone;
    }
    events.push_back(e);
}

void Session::startHold(int side, int lane, size_t idx, double songMs,const EventVisitor* visitor) {
    std::vector<LaneNote>& v = lanes_[side][lane];
    long long& ah = activeHold_[side][lane];
    if (ah >= 0 && size_t(ah) != idx) {
        const size_t old = size_t(ah);
        if (v[old].t + v[old].len <= songMs) {
            finishHold(side, lane, old,visitor);  // it ended this very frame
        } else if (v[old].t + v[old].len > v[idx].t + v[idx].len) {
            bgHolds_.push_back({uint8_t(side), uint16_t(lane), idx});  // the new one ends first
            return;
        } else {
            bgHolds_.push_back({uint8_t(side), uint16_t(lane), old});
        }
    }
    ah = (long long)idx;
}

void Session::finishHold(int side, int lane, size_t idx,const EventVisitor* visitor) {
    LaneNote& n = lanes_[side][lane][idx];
    n.state = kHeldDone;
    if (side != 1) return;
    GameEvent e{};
    e.type = GameEvent::HoldDone;
    e.id = n.id;
    e.lane = uint16_t(lane);
    e.time = n.t;
    e.length = n.len;
    emit(e,visitor);
}

void Session::update(double songMs){updateImpl(songMs,nullptr);}
void Session::updateStreaming(double songMs,const EventVisitor& visitor){
    if(!paged_||!events.empty()||!visitor)throw std::runtime_error("streamed judgment requires paged session and empty event queue");
    updateImpl(songMs,&visitor);
}
void Session::updateImpl(double songMs,const EventVisitor* visitor) {
    const double dt = lastMs_ > -1e17 ? std::max(0.0, songMs - lastMs_) : 0.0;
    lastMs_ = songMs;
    const double win = cfg_.windows[kSinful] * cfg_.rate;
    for (int lane = 0; lane < keys_; ++lane) {
        // ---- player side
        std::vector<LaneNote>& v = lanes_[1][lane];
        long long& h = activeHold_[1][lane];
        if (h >= 0) {
            LaneNote& n = v[size_t(h)];
            if (songMs >= n.t + n.len) {
                finishHold(1, lane, size_t(h),visitor);
                h = -1;
            } else {
                addHealth(0.00018 * dt / cfg_.rate);
            }
        }
        size_t& c = cursor_[1][lane];
        if (cfg_.botplay || botLane(lane)) {
            for (size_t j = c; j < v.size() && v[j].t <= songMs; ++j) {
                if (v[j].state != kPending) continue;
                if (v[j].kind == kMine || (v[j].flags & kFlagIgnore)) v[j].state = kMinePassed;
                else hitNote(lane, j, v[j].t, true,visitor);
            }
        }
        while (c < v.size() && v[c].state != kPending) ++c;
        for (size_t j = c; j < v.size() && v[j].t < songMs - win; ++j) {
            if (v[j].state != kPending) continue;
            if (v[j].kind == kMine || (v[j].flags & kFlagIgnore)) v[j].state = kMinePassed;
            else missNote(lane, j,visitor);
        }
        while (c < v.size() && v[c].state != kPending) ++c;

        // ---- opponent side (always perfect)
        std::vector<LaneNote>& o = lanes_[0][lane];
        long long& oh = activeHold_[0][lane];
        size_t& oc = cursor_[0][lane];
        while (oc < o.size() && o[oc].t <= songMs) {
            LaneNote& n = o[oc];
            if (n.state == kPending) {
                if (n.kind == kMine || (n.flags & kFlagIgnore)) {
                    n.state = kMinePassed;
                } else {
                    Count small;
                    const Count& c = countRef(n, small);
                    opponentHits.addTimes(c, uint64_t(mult_[0]));
                    if (!n.seen) skipped_.addTimes(c, uint64_t(mult_[0]));
                    // JS Engine's health drain: once a note (a stack once, as a miss), times the multiplier.
                    if (cfg_.drain != 0 && (cfg_.drainAlways || health > cfg_.drainFloor * double(mult_[0])))
                        addHealth(-cfg_.drain * double(mult_[0]));
                    n.state = n.len > 0 ? kHolding : kHit;
                    if (n.len > 0) startHold(0, lane, oc, songMs,visitor);  // a sustain still running goes on
                    GameEvent e{};
                    e.type = GameEvent::OpponentHit;
                    e.lane = uint16_t(lane);
                    e.time = n.t;
                    e.length = n.len;
                    e.flags = n.flags;
                    e.noteType = n.type;
                    e.id = n.id;
                    e.stack = uint32_t(std::min<uint64_t>(c.sat64(), UINT32_MAX));
                    emit(e,visitor);
                }
            }
            ++oc;
        }
        if (oh >= 0 && songMs >= o[size_t(oh)].t + o[size_t(oh)].len) {
            o[size_t(oh)].state = kHeldDone;
            oh = -1;
        }
    }
    // Holds overlapped by a later one in their lane, each to its own end.
    // Each surviving hold is copied at most once. Do not sort by end
    // time or combine health increments: both would alter frame semantics.
    size_t kept = 0;
    for (size_t i = 0; i < bgHolds_.size(); ++i) {
        const BgHold b = bgHolds_[i];
        LaneNote& n = lanes_[b.side][b.lane][b.idx];
        if (n.state != kHolding) continue;
        if (songMs >= n.t + n.len) {
            finishHold(b.side, b.lane, b.idx,visitor);
        } else {
            if (b.side == 1) addHealth(0.00018 * dt / cfg_.rate);
            bgHolds_[kept++] = b;
        }
    }
    bgHolds_.resize(kept);
}

void Session::rewindTo(double songMs) {
    if(paged_)throw std::runtime_error("paged GHX rewind requires a new session");
    for (int s = 0; s < 2; ++s)
        for (int l = 0; l < keys_; ++l) {
            std::vector<LaneNote>& v = lanes_[s][l];
            const size_t first = size_t(std::lower_bound(v.begin(), v.end(), songMs,
                                                         [](const LaneNote& n, double t) { return n.t < t; }) - v.begin());
            for (size_t i = first; i < v.size(); ++i) {
                v[i].state = kPending;
                v[i].seen = 0;
            }
            cursor_[s][l] = first;
            activeHold_[s][l] = -1;
        }
    bgHolds_.clear();
    lastMs_ = -1e18;
}

void Session::skipTo(double songMs) {
    if(paged_)throw std::runtime_error("paged GHX skip is not supported");
    for (int s = 0; s < 2; ++s)
        for (int l = 0; l < keys_; ++l) {
            std::vector<LaneNote>& v = lanes_[s][l];
            const size_t first = size_t(std::lower_bound(v.begin(), v.end(), songMs,
                                                         [](const LaneNote& n, double t) { return n.t < t; }) - v.begin());
            for (size_t i = 0; i < first; ++i) v[i].state = kMinePassed;  // passed by, no judgement
            cursor_[s][l] = first;
            activeHold_[s][l] = -1;
        }
    bgHolds_.clear();
    lastMs_ = songMs;
}

Count Session::judged() const {
    Count n;
    for (const Count& c : counts) n += c;
    return n;
}

// Psych's accuracy: each judged note's rating worth (1, 0.7, 0.35, 0) over
// every note judged or missed - from the counts themselves, so it stays exact
// to a double's precision at any size.
double Session::accuracy() const {
    const Count total = judged() + misses;
    if (total.isZero()) return 1.0;
    double a = 0;
    for (int r = 0; r < kRatingCount; ++r)
        if (kRatings[r].accuracy > 0) a += kRatings[r].accuracy * Count::ratio(counts[size_t(r)], total);
    return a;
}

std::string Session::rank() const {
    if ((judged() + misses).isZero()) return "-";
    const double a = accuracy();
    if (a >= 0.995 && misses.isZero()) return "S+";
    if (a >= 0.95) return "S";
    if (a >= 0.90) return "A";
    if (a >= 0.80) return "B";
    if (a >= 0.70) return "C";
    return "D";
}

std::string Session::clearLabel() const {
    if (judged().isZero()) return "";
    if (misses.isZero()) {
        if ((counts[kGrace] + counts[kMortal] + counts[kSinful]).isZero()) return "SFC";  // Psych Engine's names
        if ((counts[kMortal] + counts[kSinful]).isZero()) return "GFC";
        return "FC";
    }
    return misses < Count(10) ? "SDCB" : "Clear";
}

Count Session::countsIn(int side, int lane, size_t from, size_t to) const {
    // appendPaged validates each stored record as a unit. The HUD can
    // use the span of untouched slots without walking every future note.
    if (paged_ && !endpointIndexInvalid_[side][lane]) return Count(uint64_t(to - from));
    const std::vector<LaneNote>& v = lanes_[side][lane];
    const std::vector<Count>& sums = sums_[side][lane];
    Count out;
    CountTally tally;  // each big count once, times its notes (issue #123)
    auto add = [&](size_t a, size_t b) {
        for (size_t i = a; i < b; ++i) addNoteTo(tally, v[i]);
    };
    // The whole steps in between from the running counts, the notes around them one by one.
    const size_t b0 = (from + kSumStep - 1) / kSumStep, b1 = to / kSumStep;
    if (b1 > b0 && b1 < sums.size()) {
        add(from, b0 * kSumStep);
        out += sums[b1];
        out -= sums[b0];
        add(b1 * kSumStep, to);
    } else {
        add(from, to);
    }
    tally.addTo(out);
    return out;
}

Count Session::pendingUntil(int side, double toMs) const {
    side &= 1;
    Count total;
    CountTally tally;  // each big count once, times its notes (issue #123)
    auto addNote = [&](const LaneNote& n) { addNoteTo(tally, n); };
    // A key plays notes in its hit window, past a note still unplayed: those
    // one by one; after them every note waits for its turn.
    const double played = lastMs_ + cfg_.windows[kSinful] * cfg_.rate + 100.0;
    for (int l = 0; l < keys_; ++l) {
        const std::vector<LaneNote>& v = lanes_[side][l];
        if (activeHold_[side][l] >= 0) addNote(v[size_t(activeHold_[side][l])]);
        size_t c = cursor_[side][l];
        if (c >= v.size() || v[c].t > toMs) continue;
        const size_t end = size_t(std::upper_bound(v.begin() + long(c), v.end(), toMs,
                                                   [](double t, const LaneNote& n) { return t < n.t; }) - v.begin());
        if (side == 1 && !cfg_.botplay && !botLane(l))
            for (; c < end && v[c].t <= played; ++c)
                if (v[c].state == kPending) addNote(v[c]);
        if (c < end) total += countsIn(side, l, c, end);
    }
    for (const BgHold& b : bgHolds_)
        if (b.side == side) addNote(lanes_[b.side][b.lane][b.idx]);
    tally.addTo(total);
    return mult_[side] == 1 ? total : total.times(uint64_t(mult_[side]));
}

bool Session::allResolved() const {
    if(paged_ && !pagedInputComplete_)return false;
    if (!bgHolds_.empty()) return false;
    for (int s = 0; s < 2; ++s)
        for (int l = 0; l < keys_; ++l) {
            if (activeHold_[s][l] >= 0) return false;
            if (cursor_[s][l] < lanes_[s][l].size()) return false;
        }
    return true;
}

}  // namespace gh
