#pragma once

#include "session.hpp"
#include <optional>

namespace gh {

// One instance per lane and draw pass. Identical heads may share pixels,
// never a record ID or a judgement. Scripted per-note visuals opt out.
class GhxLaneBatch {
    bool enabled_, adaptive_;
    std::optional<LaneNote> head_, trail_;

    static bool same(const std::optional<LaneNote>& previous, const LaneNote& note) {
        return previous && previous->t == note.t && previous->kind == note.kind &&
               previous->flags == note.flags && previous->type == note.type && previous->state == note.state;
    }

public:
    GhxLaneBatch(bool individual, bool adaptive, bool perNoteVisuals)
        : enabled_(individual && !perNoteVisuals), adaptive_(adaptive) {}

    bool shareTrail(const LaneNote& note) {
        if (!enabled_ || !adaptive_) return false;
        if (same(trail_, note) && trail_->len == note.len) return true;
        trail_ = note;
        return false;
    }

    bool sharesHead(const LaneNote& note) const {
        return enabled_ && (adaptive_ || note.len <= 0) && same(head_, note);
    }

    void submitted(const LaneNote& note) { if (enabled_) head_ = note; }
};

}  // namespace gh
