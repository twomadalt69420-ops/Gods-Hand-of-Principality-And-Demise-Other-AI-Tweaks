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
    require(p.sourceOptions.maxNotes>0,"invalid GHX admission budget");
    return p;
}
}
struct GhxPagedSession::Checkpoint {
    Session session;
    bool hasPage=false;
    uint64_t pageIndex=0;
    size_t row=0,peak=0;
    uint64_t loaded=0,skipped=0,lookAheadLimits=0;
    double horizon=0,requiredHorizon=0,lastCall=0,lastCompact=0,lastJudged=0;
    bool called=false,compacted=false,judged=false,finished=false;
};
GhxPagedSession::~GhxPagedSession()=default;
GhxPagedSession::GhxPagedSession(const std::string& path,const SessionConfig& cfg,const GhxPagingConfig& paging)
    :options_(checked(paging)),source_(std::make_unique<GhxGameplaySource>(path,"Normal",options_.extraKeys,options_.sourceOptions,options_.maxPageNotes)),
     owned_(std::make_unique<Session>()),session_(*owned_) {
    restart(cfg);
}
GhxPagedSession::GhxPagedSession(std::unique_ptr<GhxGameplaySource> source,Session& target,
                                 const SessionConfig& cfg,const GhxPagingConfig& paging)
    :options_(checked(paging)),source_(std::move(source)),session_(target) {
    require(bool(source_),"missing GHX prepared source");
    restart(cfg);
}
void GhxPagedSession::restart(const SessionConfig& cfg) {
    require(source_->count()<=options_.sourceOptions.maxNotes,"GHX admission budget exceeded");
    checkpoint_.reset();source_->restart();page_=nullptr;row_=peak_=0;loaded_=skipped_=lookAheadLimits_=0;
    called_=compacted_=judged_=failed_=finished_=false;
    lastCall_=lastCompact_=lastJudged_=0;
    require(source_->chronological(),"paged judgement requires globally time-ordered GHX records");
    double rate=cfg.rate>0?cfg.rate:1;
    double window=cfg.windows[kSinful]>0?cfg.windows[kSinful]:1;
    require(std::isfinite(rate)&&std::isfinite(window)&&std::isfinite(rate*window),"invalid judgement window");
    // Cover the largest configured window even if custom windows are not monotone.
    for(auto w:cfg.windows){require(std::isfinite(w),"invalid judgement window");window=std::max(window,double(w));}
    requiredHorizon_=rate*window;require(std::isfinite(requiredHorizon_),"invalid judgement horizon");
    horizon_=std::max(options_.lookAheadMs,requiredHorizon_);
    session_.initPaged(source_->metadata(),cfg,source_->normalPlayerNotes(),source_->normalOpponentNotes());
}
void GhxPagedSession::seekPractice(double songMs,const SessionConfig& cfg) {
    require(std::isfinite(songMs)&&cfg.practice,"GHX seek requires finite practice time");
    restart(cfg);
    try {
        row_=source_->seek(songMs);page_=&source_->currentPage();
        skipped_=source_->currentOrdinal()+row_;
        prepare(songMs);
        // No judgement until the next explicit update; previous heads (including
        // sustains crossing the target) are skipped, not awarded or missed.
    }catch(...){failed_=true;throw;}
}
void GhxPagedSession::saveCheckpoint() {
    require(!failed_&&judged_&&lastCall_==lastJudged_&&session_.events.empty(),
            "checkpoint requires a completed frame and consumed events");
    // Discard the old snapshot before copying: at most one extra Session.
    checkpoint_.reset();
    auto cp=std::make_unique<Checkpoint>();
    cp->session=session_;
    cp->hasPage=page_!=nullptr;cp->pageIndex=cp->hasPage?source_->nextPageIndex()-1:0;
    cp->row=row_;cp->peak=peak_;cp->loaded=loaded_;cp->skipped=skipped_;cp->lookAheadLimits=lookAheadLimits_;
    cp->horizon=horizon_;cp->requiredHorizon=requiredHorizon_;cp->lastCall=lastCall_;cp->lastCompact=lastCompact_;cp->lastJudged=lastJudged_;
    cp->called=called_;cp->compacted=compacted_;cp->judged=judged_;cp->finished=finished_;
    checkpoint_=std::move(cp);
}
double GhxPagedSession::restoreCheckpoint() {
    require(bool(checkpoint_),"no GHX checkpoint");
    const auto& cp=*checkpoint_;
    try {
        if(cp.hasPage) {
            page_=&source_->restorePage(cp.pageIndex);
            require(cp.row<=page_->size(),"invalid checkpoint row");
        } else {source_->restart();page_=nullptr;}
        session_=cp.session;row_=cp.row;peak_=cp.peak;loaded_=cp.loaded;skipped_=cp.skipped;lookAheadLimits_=cp.lookAheadLimits;
        horizon_=cp.horizon;requiredHorizon_=cp.requiredHorizon;lastCall_=cp.lastCall;lastCompact_=cp.lastCompact;lastJudged_=cp.lastJudged;
        called_=cp.called;compacted_=cp.compacted;judged_=cp.judged;finished_=cp.finished;failed_=false;
        return lastJudged_;
    }catch(...){failed_=true;throw;}
}
void GhxPagedSession::clearCheckpoint(){checkpoint_.reset();}
void GhxPagedSession::prepare(double songMs) {
    require(!failed_,"paged session invalid after an earlier failure");
    require(std::isfinite(songMs)&&(!called_||songMs>=lastCall_),"paged judgement is forward-only");
    double until=songMs+horizon_,requiredUntil=songMs+requiredHorizon_;
    require(std::isfinite(until)&&std::isfinite(requiredUntil),"paged time overflow");
    called_=true;lastCall_=songMs;
    if(judged_ && (!compacted_||lastJudged_-lastCompact_>=options_.compactIntervalMs)) {
        session_.compactPaged(lastJudged_-options_.retentionMs);
        lastCompact_=lastJudged_;compacted_=true;
    }
    bool triedPressureCompaction=false;
    for(;;) {
        if(!page_ || row_==page_->size()) {
            if(source_->done())break;
            page_=&source_->next();row_=0;
            require(source_->done()||!page_->empty(),"GHX pagination stalled");
            if(page_->empty())break;
        }
        if((*page_)[row_].note.time>until)break;
        if(session_.pagedResidentNotes()>=options_.maxActiveNotes && judged_&&!triedPressureCompaction){
            session_.compactPaged(lastJudged_-options_.retentionMs);
            triedPressureCompaction=true;
        }
        if(session_.pagedResidentNotes()>=options_.maxActiveNotes){
            if(options_.adaptiveLookAhead&&(*page_)[row_].note.time>requiredUntil){
                if(lookAheadLimits_!=UINT64_MAX)++lookAheadLimits_;
                break; // keep row/identity unchanged; retry on the next call
            }
            throw std::runtime_error("GHX active note budget exceeded; required judgement notes cannot be deferred (increase budget or reduce retention/lookahead)");
        }
        session_.appendPaged((*page_)[row_].note,(*page_)[row_].id);
        ++row_;++loaded_;peak_=std::max(peak_,session_.pagedResidentNotes());
    }
    if(!finished_&&source_->done()&&(!page_||row_==page_->size())) {
        require(skipped_<=source_->count()&&loaded_==source_->count()-skipped_,"GHX incremental input count mismatch");
        session_.finishPagedInput();finished_=true;
    }
}
void GhxPagedSession::update(double songMs) {
    try{prepare(songMs);session_.update(songMs);lastJudged_=songMs;judged_=true;}
    catch(...){failed_=true;throw;}
}
void GhxPagedSession::updateStreaming(double songMs,const Session::EventVisitor& visitor){
    try{prepare(songMs);session_.updateStreaming(songMs,visitor);lastJudged_=songMs;judged_=true;}
    catch(...){failed_=true;throw;}
}
void GhxPagedSession::press(int lane,double songMs) {
    try{prepare(songMs);session_.press(lane,songMs);}catch(...){failed_=true;throw;}
}
void GhxPagedSession::pressAt(int lane,double eventMs,double frameMs) {
    try{require(std::isfinite(eventMs)&&eventMs<=frameMs,"invalid input timestamp");prepare(frameMs);session_.press(lane,eventMs);}
    catch(...){failed_=true;throw;}
}
void GhxPagedSession::releaseAt(int lane,double eventMs,double frameMs) {
    try{require(std::isfinite(eventMs)&&eventMs<=frameMs,"invalid input timestamp");prepare(frameMs);session_.release(lane,eventMs);}
    catch(...){failed_=true;throw;}
}
void GhxPagedSession::release(int lane,double songMs) {
    try{prepare(songMs);session_.release(lane,songMs);}catch(...){failed_=true;throw;}
}
}
#endif
