#pragma once
#include "session.hpp"
#include <cstddef>
#include <functional>
namespace gh {
// Draw-only projection; no mutation or note grouping. A draw budget limits
// graphics submissions, never judgment or record counts.
struct GhxVisibleNote {
    uint64_t id;
    int side,lane;
    double fromMs,toMs;
    uint8_t state,kind;
    bool sustain,head;
};
struct GhxViewStats {uint64_t visible=0,submitted=0;};
GhxViewStats ghxVisibleNotes(const Session& session,double from,double to,size_t budget,
                            const std::function<void(const GhxVisibleNote&)>& draw);
}
