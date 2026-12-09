#pragma once
#include "chart.hpp"
#include "common.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <string_view>
namespace gh {
// Explicit whitelist. Unknown events are rejected, not silently discarded.
inline bool ghxScriptOptIn(const Chart& c) {
    auto p=c.extra("ghxPagedScripts");return p && *p=="true";
}
inline bool ghxPsychEvent(std::string_view n) {
    return n=="Hey!" || n=="Set GF Speed" || n=="Play Animation" ||
           n=="Camera Follow Pos" || n=="Alt Idle Animation" ||
           n=="Screen Shake" || n=="Change Character" || n=="Play Sound" ||
           n=="Set Camera Zoom" || n=="Set Cam Zoom" || n=="Tween Camera Zoom" ||
           n=="Enable Camera Bop" || n=="Disable Camera Bop";
}
inline bool ghxEventAllowed(std::string_view n) {
    return ghxPsychEvent(n) || n=="Add Camera Zoom" || n=="Change Scroll Speed" ||
           n=="Change Song Name" || n=="Credits Popup" || n=="Windows Notification" ||
           n=="Change Note Multiplier";
}
inline double ghxEventNumber(const std::string& value,double fallback) {
    if(value.empty())return fallback;
    char* end=nullptr;double x=std::strtod(value.c_str(),&end);
    if(end==value.c_str() || *end || !std::isfinite(x))throw std::runtime_error("Paged GHX: invalid event numeric value");
    return x;
}
inline double ghxMinScrollMultiplier(const Chart& c) {
    double minSpeed=1;
    for(const auto& e:c.events) {
        if(!std::isfinite(e.timeMs)||!ghxEventAllowed(e.name))
            throw std::runtime_error("Paged GHX: unsupported event: "+e.name);
        if(e.name=="Change Note Multiplier") {
            if(ghxEventNumber(e.v1,1)!=1)
                throw std::runtime_error("Paged GHX: note multipliers are forbidden");
        }
        if(e.name=="Change Scroll Speed") {
            const double target=ghxEventNumber(e.v1,1),dur=ghxEventNumber(e.v2,0);
            if(target<=0||target>1000||dur<0)throw std::runtime_error("Paged GHX: invalid scroll speed event");
            minSpeed=std::min(minSpeed,target);
        }
    }
    return minSpeed;
}
// Lua's number-based callback API cannot distinguish consecutive ordinals
// beyond 2^53. Native GHX identities remain uint64_t.
inline void ghxCheckScriptIdentityRange(const Chart& c,uint64_t count){
    if(ghxScriptOptIn(c)&&count>(uint64_t(1)<<53)+1)
        throw std::runtime_error("Paged GHX: physical IDs exceed exact Lua numeric range");
}
// Beat/step counters are signed 64-bit, but the shared double clock and
// Lua callbacks need consecutive exact integers. Sections remain int-indexed.
inline void ghxCheckGraphicalClock(const Chart& c,double ms){
    constexpr double limit=kClockIndexLimit;
    const double step=c.beatAt(ms)*4.0;
    if(!std::isfinite(ms)||std::abs(ms/1000.0)>limit||
       !std::isfinite(step)||std::abs(step)>limit||
       c.sections.size()>size_t(std::numeric_limits<int>::max()))
        throw std::runtime_error("Paged GHX: chart exceeds exact graphical clock/section range");
}
inline bool ghxNeedsPsych(const Chart& c) {
    return ghxScriptOptIn(c)||std::any_of(c.events.begin(),c.events.end(),
        [](const psych::ChartEvent& e){return ghxPsychEvent(e.name);});
}
}
