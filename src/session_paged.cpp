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
    require(v.size()<uint64_t(std::numeric_limits<long long>::max())&&pagedResident_<SIZE_MAX,"GHX resident index overflow");
    require(v.empty()||n.time>=v.back().t,"out-of-order paged note");
    LaneNote ln;ln.t=n.time;ln.len=n.length;ln.id=id;ln.type=n.type;
    ln.kind=n.kind;ln.flags=n.flags;ln.stack=1;
    v.push_back(ln);++pagedResident_;
    if(!endpointIndexInvalid_[n.side][n.lane]){
        auto& ends=endpointMax_[n.side][n.lane];
        double end=ln.t+double(ln.len);
        if((v.size()-1)%kEndpointGroup==0)ends.push_back(end);
        else ends.back()=std::max(ends.back(),end);
    }
    maxSus_[n.side][n.lane]=std::max(maxSus_[n.side][n.lane],double(n.length));
}
void Session::rebuildEndpointIndex(int side,int lane){
    auto& ends=endpointMax_[side][lane];ends.clear();
    if(endpointIndexInvalid_[side][lane])return;
    const auto& v=lanes_[side][lane];
    ends.reserve(v.size()/kEndpointGroup+1);
    for(size_t i=0;i<v.size();++i){
        double end=v[i].t+double(v[i].len);
        if(i%kEndpointGroup==0)ends.push_back(end);
        else ends.back()=std::max(ends.back(),end);
    }
    if(ends.empty()||ends.capacity()>2*ends.size()+64)std::vector<double>(ends).swap(ends);
}
size_t Session::nextOverlapCandidate(int side,int lane,size_t index,double from)const{
    const auto& v=lanes_[side][lane];
    if(index>=v.size())return v.size();
    if(!paged_||endpointIndexInvalid_[side][lane]||!std::isfinite(from))return index;
    const auto& ends=endpointMax_[side][lane];
    if(ends.size()!=(v.size()-1)/kEndpointGroup+1)return index;
    while(index<v.size()){
        size_t group=index/kEndpointGroup;
        if(!(ends[group]<from))break;
        index+=std::min(v.size()-index,kEndpointGroup-index%kEndpointGroup);
    }
    return index;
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
                bgHolds_[refs[nextRef++]].idx=write;
            }
            if(write!=read)v[write]=v[read];
            ++write;
        }
        const size_t removed=stop-write;
        // The entire untouched suffix shifts by the same number of slots.
        if(oldActive>=0&&size_t(oldActive)>=stop)active=oldActive-static_cast<long long>(removed);
        for(;nextRef<refs.size();++nextRef)bgHolds_[refs[nextRef]].idx-=removed;
        std::move(v.begin()+stop,v.end(),v.begin()+write);
        pagedResident_-=removed;v.resize(old-removed);
        auto& cursor=cursor_[s][l];cursor=0;
        while(cursor<v.size()&&v[cursor].state!=kPending)++cursor;
        if(lostMax){
            maxSus_[s][l]=0;
            for(const auto& n:v)maxSus_[s][l]=std::max(maxSus_[s][l],double(n.len));
        }
        rebuildEndpointIndex(s,l);
        if(v.empty()||v.capacity()>2*v.size()+64)std::vector<LaneNote>(v).swap(v);
    }
}
}
