#include "ghx_view.hpp"
#include <cmath>
#include <stdexcept>
namespace gh {
GhxViewStats ghxVisibleNotes(const Session& session,double from,double to,size_t budget,
                            const std::function<void(const GhxVisibleNote&)>& draw) {
    if(!std::isfinite(from)||!std::isfinite(to)||from>to)
        throw std::runtime_error("invalid GHX viewport");
    GhxViewStats stats;
    for(int s=0;s<2;++s)for(int l=0;l<session.keys();++l) {
        const auto& lane=session.lane(s,l);
        auto it=std::lower_bound(lane.begin(),lane.end(),from-session.maxSustain(s,l),
                                [](const LaneNote& n,double t){return n.t<t;});
        for(size_t i=session.nextOverlapCandidate(s,l,size_t(it-lane.begin()),from);
            i<lane.size()&&lane[i].t<=to;i=session.nextOverlapCandidate(s,l,i+1,from)) {
            const auto& n=lane[i];
            if(n.state!=kPending&&n.state!=kHolding)continue;
            double end=n.t+n.len;
            if(end<from)continue;
            bool head=n.state==kPending&&n.t>=from;
            bool sustain=n.len>0&&end>=from;
            if(!head&&!sustain)continue;
            ++stats.visible;
            if(stats.submitted>=budget)continue;
            ++stats.submitted;
            if(draw)draw({n.id,s,l,std::max(from,n.t),std::min(to,end),
                          n.state,n.kind,sustain,head});
        }
    }
    return stats;
}
}
