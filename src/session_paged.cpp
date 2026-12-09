#include "session.hpp"
#include <cmath>
#include <limits>
#include <stdexcept>
namespace gh {
namespace {
void require(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
}
void Session::initPaged(const Chart& metadata,const SessionConfig& cfg,const Count& player,const Count& opponent) {
    require(metadata.notes.empty() && metadata.preserveIndividualNotes && !metadata.compressedSpam,
            "paged session requires strict GHX metadata only");
    init(metadata,cfg);
    totalPlayerNotes=player;totalOpponentNotes=opponent;
    paged_=true;pagedInputComplete_=false;pagedResident_=0;
}
void Session::appendPaged(const Note& n,uint64_t id) {
    require(paged_&&!pagedInputComplete_,"paged input not open");
    require(id<=UINT32_MAX && n.side<=1 && n.lane<keys_ && n.count32()==1 &&
            !(n.flags&kFlagBigCount) && std::isfinite(n.time) && std::isfinite(n.length) && n.length>=0,
            "invalid individual paged note");
    auto& v=lanes_[n.side][n.lane];
    require(v.empty()||n.time>=v.back().t,"out-of-order paged note");
    LaneNote ln;ln.t=n.time;ln.len=n.length;ln.id=uint32_t(id);ln.type=n.type;
    ln.kind=n.kind;ln.flags=n.flags;ln.stack=1;
    v.push_back(ln);++pagedResident_;
    maxSus_[n.side][n.lane]=std::max(maxSus_[n.side][n.lane],double(n.length));
}
void Session::finishPagedInput() {
    require(paged_,"not a paged session");pagedInputComplete_=true;
}
void Session::compactPaged(double cutoff) {
    require(paged_ && std::isfinite(cutoff),"invalid paged compaction");
    std::array<std::vector<size_t>,2*kMaxKeys> holds;
    for(size_t i=0;i<bgHolds_.size();++i) {
        const auto& b=bgHolds_[i];holds[size_t(b.side)*kMaxKeys+b.lane].push_back(i);
    }
    for(int s=0;s<2;++s)for(int l=0;l<keys_;++l) {
        auto& v=lanes_[s][l];if(v.empty())continue;
        auto discard=[&](const LaneNote& n){return n.t<cutoff && n.state!=kPending && n.state!=kHolding;};
        if(std::none_of(v.begin(),v.end(),discard))continue;
        const size_t old=v.size();std::vector<size_t> remap(old,SIZE_MAX);size_t write=0;
        for(size_t read=0;read<old;++read)if(!discard(v[read])) {
            remap[read]=write;if(write!=read)v[write]=v[read];++write;
        }
        auto& active=activeHold_[s][l];
        if(active>=0) {
            require(size_t(active)<old&&remap[size_t(active)]!=SIZE_MAX,"lost active hold during compaction");
            active=static_cast<long long>(remap[size_t(active)]);
        }
        for(size_t i:holds[size_t(s)*kMaxKeys+l]) {
            auto& b=bgHolds_[i];
            require(b.idx<old&&remap[b.idx]!=SIZE_MAX,"lost background hold during compaction");
            b.idx=uint32_t(remap[b.idx]);
        }
        pagedResident_-=old-write;v.resize(write);
        auto& cursor=cursor_[s][l];cursor=0;
        while(cursor<v.size()&&v[cursor].state!=kPending)++cursor;
        maxSus_[s][l]=0;
        for(const auto& n:v)maxSus_[s][l]=std::max(maxSus_[s][l],n.len);
        if(v.empty()||v.capacity()>2*v.size()+64)std::vector<LaneNote>(v).swap(v);
    }
}
}
