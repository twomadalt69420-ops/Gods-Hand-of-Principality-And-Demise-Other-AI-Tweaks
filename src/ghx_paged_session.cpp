#include "ghx_paged_session.hpp"
#ifdef GH_ENABLE_GHX
#include <algorithm>
#include <cmath>
#include <stdexcept>
namespace gh {
namespace {
void require(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
GhxPagingConfig checked(GhxPagingConfig p) {
    require(std::isfinite(p.lookAheadMs)&&p.lookAheadMs>=0&&std::isfinite(p.retentionMs)&&p.retentionMs>=0&&
            std::isfinite(p.compactIntervalMs)&&p.compactIntervalMs>0&&p.maxActiveNotes>0&&
            p.maxActiveNotes<=UINT32_MAX,"invalid GHX paging configuration");
    require(p.sourceOptions.maxNotes>0 && p.sourceOptions.maxNotes<=uint64_t(UINT32_MAX)+1,
            "paged judgement admission budget must fit the current 32-bit gameplay ID range");
    return p;
}
}
GhxPagedSession::GhxPagedSession(const std::string& path,const SessionConfig& cfg,const GhxPagingConfig& paging)
    :options_(checked(paging)),source_(path,"Normal",options_.extraKeys,options_.sourceOptions,options_.maxPageNotes) {
    require(source_.chronological(),"paged judgement requires globally time-ordered GHX records");
    require(source_.count()<=uint64_t(UINT32_MAX)+1,"paged judgement exceeds existing 32-bit gameplay ID range");
    double rate=cfg.rate>0?cfg.rate:1;
    double window=cfg.windows[kSinful]>0?cfg.windows[kSinful]:1;
    require(std::isfinite(rate)&&std::isfinite(window)&&std::isfinite(rate*window),"invalid judgement window");
    horizon_=std::max(options_.lookAheadMs,rate*window);
    session_.initPaged(source_.metadata(),cfg,source_.normalPlayerNotes(),source_.normalOpponentNotes());
}
void GhxPagedSession::prepare(double songMs) {
    require(!failed_,"paged session invalid after an earlier failure");
    require(std::isfinite(songMs)&&(!called_||songMs>=lastCall_),"paged judgement is forward-only");
    double until=songMs+horizon_;require(std::isfinite(until),"paged time overflow");
    called_=true;lastCall_=songMs;
    if(judged_ && (!compacted_||lastJudged_-lastCompact_>=options_.compactIntervalMs)) {
        session_.compactPaged(lastJudged_-options_.retentionMs);
        lastCompact_=lastJudged_;compacted_=true;
    }
    for(;;) {
        if(!page_ || row_==page_->size()) {
            if(source_.done())break;
            page_=&source_.next();row_=0;
            require(source_.done()||!page_->empty(),"GHX pagination stalled");
            if(page_->empty())break;
        }
        if((*page_)[row_].note.time>until)break;
        if(session_.pagedResidentNotes()>=options_.maxActiveNotes && judged_)
            session_.compactPaged(lastJudged_-options_.retentionMs);
        require(session_.pagedResidentNotes()<options_.maxActiveNotes,
                "GHX active note budget exceeded; reduce lookahead or increase the explicit budget");
        session_.appendPaged((*page_)[row_].note,(*page_)[row_].id);
        ++row_;++loaded_;peak_=std::max(peak_,session_.pagedResidentNotes());
    }
    if(!finished_&&source_.done()&&(!page_||row_==page_->size())) {
        require(loaded_==source_.count(),"GHX incremental input count mismatch");
        session_.finishPagedInput();finished_=true;
    }
}
void GhxPagedSession::update(double songMs) {
    try{prepare(songMs);session_.update(songMs);lastJudged_=songMs;judged_=true;}
    catch(...){failed_=true;throw;}
}
void GhxPagedSession::press(int lane,double songMs) {
    try{prepare(songMs);session_.press(lane,songMs);}catch(...){failed_=true;throw;}
}
void GhxPagedSession::release(int lane,double songMs) {
    try{prepare(songMs);session_.release(lane,songMs);}catch(...){failed_=true;throw;}
}
}
#endif
