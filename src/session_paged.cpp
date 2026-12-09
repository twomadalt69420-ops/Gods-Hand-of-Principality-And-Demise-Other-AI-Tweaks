#include "session.hpp"
#include <algorithm>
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
    require(n.side<=1 && n.lane<keys_ && n.count32()==1 &&
            !(n.flags&kFlagBigCount) && std::isfinite(n.time) && std::isfinite(n.length) && n.length>=0,
            "invalid individual paged note");
    auto& v=lanes_[n.side][n.lane];
    require(v.empty()||n.time>=v.back().t,"out-of-order paged note");
    LaneNote ln;ln.t=n.time;ln.len=n.length;ln.id=id;ln.type=n.type;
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
        // Only heads strictly before the cutoff can be removed. Future
        // notes cannot be discarded (all paged lengths are nonnegative).
        const auto stop=size_t(std::lower_bound(v.begin(),v.end(),cutoff,
            [](const LaneNote& n,double t){return n.t<t;})-v.begin());
        auto discard=[&](const LaneNote& n){return n.t+n.len<cutoff && n.state!=kPending && n.state!=kHolding;};
        size_t first=0;while(first<stop&&!discard(v[first]))++first;
        if(first==stop)continue;
        const size_t old=v.size();
        // Sparse remapping: only live hold references need their index
        // adjusted. Sort references, not notes or the background event list.
        auto& refs=holds[size_t(s)*kMaxKeys+l];
        std::sort(refs.begin(),refs.end(),[&](size_t a,size_t b){return bgHolds_[a].idx<bgHolds_[b].idx;});
        auto& active=activeHold_[s][l];const auto oldActive=active;
        if(oldActive>=0)require(size_t(oldActive)<old&&!discard(v[size_t(oldActive)]),"lost active hold during compaction");
        for(size_t i:refs)require(bgHolds_[i].idx<old&&!discard(v[bgHolds_[i].idx]),"lost background hold during compaction");
        size_t nextRef=0;
        while(nextRef<refs.size()&&bgHolds_[refs[nextRef]].idx<first)++nextRef;
        size_t write=first;
        bool lostMax=false;
        for(size_t read=first;read<stop;++read){
            if(discard(v[read])){
                lostMax=lostMax||double(v[read].len)==maxSus_[s][l];
                continue;
            }
            if(oldActive>=0&&size_t(oldActive)==read)active=static_cast<long long>(write);
            while(nextRef<refs.size()&&bgHolds_[refs[nextRef]].idx==read){
                bgHolds_[refs[nextRef++]].idx=uint32_t(write);
            }
            if(write!=read)v[write]=v[read];
            ++write;
        }
        const size_t removed=stop-write;
        // The entire untouched suffix shifts by the same number of slots.
        if(oldActive>=0&&size_t(oldActive)>=stop)active=oldActive-static_cast<long long>(removed);
        for(;nextRef<refs.size();++nextRef)bgHolds_[refs[nextRef]].idx-=uint32_t(removed);
        std::move(v.begin()+stop,v.end(),v.begin()+write);
        pagedResident_-=removed;v.resize(old-removed);
        auto& cursor=cursor_[s][l];cursor=0;
        while(cursor<v.size()&&v[cursor].state!=kPending)++cursor;
        if(lostMax){
            maxSus_[s][l]=0;
            for(const auto& n:v)maxSus_[s][l]=std::max(maxSus_[s][l],double(n.len));
        }
        if(v.empty()||v.capacity()>2*v.size()+64)std::vector<LaneNote>(v).swap(v);
    }
}
}
