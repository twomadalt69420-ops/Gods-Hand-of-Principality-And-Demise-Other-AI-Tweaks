#pragma once
#include "session.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>
namespace gh {
struct GhxScriptNoteRef {uint64_t id;int side,lane;size_t index;};
// Snapshot contains only currently resident notes, in physical chart order.
// The caller invalidates it before any append, compaction, or restart.
inline std::vector<GhxScriptNoteRef> ghxScriptWindow(const Session& s,double from,double to,
                                                    size_t budget=2000000) {
    if(!std::isfinite(from)||!std::isfinite(to)||from>to)throw std::runtime_error("invalid GHX script window");
    std::vector<GhxScriptNoteRef> refs;
    for(int side=0;side<2;++side)for(int lane=0;lane<s.keys();++lane) {
        const auto& v=s.lane(side,lane);
        auto it=std::lower_bound(v.begin(),v.end(),from-s.maxSustain(side,lane),
            [](const LaneNote& n,double t){return n.t<t;});
        for(size_t i=s.nextOverlapCandidate(side,lane,size_t(it-v.begin()),from);
            i<v.size()&&v[i].t<=to;i=s.nextOverlapCandidate(side,lane,i+1,from)){
            const auto& n=v[i];
            if(n.t<from && (n.state!=kHolding||n.t+n.len<from))continue;
            if(refs.size()>=budget)throw std::runtime_error("GHX script window budget exceeded");
            refs.push_back({n.id,side,lane,i});
        }
    }
    std::sort(refs.begin(),refs.end(),[](const auto& a,const auto& b){return a.id<b.id;});
    return refs;
}
}
