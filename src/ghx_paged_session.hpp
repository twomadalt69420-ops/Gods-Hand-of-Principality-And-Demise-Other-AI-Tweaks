#pragma once
#include "ghx_paged.hpp"
#include "session.hpp"
namespace gh {
struct GhxPagingConfig {
    double lookAheadMs=2000,retentionMs=500,compactIntervalMs=250;
    size_t maxActiveNotes=2000000,maxPageNotes=8192;
    GhxPageOptions sourceOptions{};
    bool extraKeys=true;
};
class GhxPagedSession {
public:
    GhxPagedSession(const std::string& path,const SessionConfig& config={},const GhxPagingConfig& paging={});
    void update(double songMs);
    void press(int lane,double songMs);
    void release(int lane,double songMs);
    const Session& session() const {return session_;}
    const Chart& metadata() const {return source_.metadata();}
    uint64_t loadedNotes() const {return loaded_;}
    size_t activeNotes() const {return session_.pagedResidentNotes();}
    size_t peakActiveNotes() const {return peak_;}
    size_t cachedNotes() const {return source_.cachedNotes();}
    bool failed() const {return failed_;}
    bool allResolved() const {return !failed_ && session_.allResolved();}
    void clearEvents() {session_.events.clear();}
private:
    void prepare(double songMs);
    GhxPagingConfig options_;
    GhxGameplaySource source_;
    Session session_;
    const std::vector<GhxPageNote>* page_=nullptr;
    size_t row_=0,peak_=0;
    uint64_t loaded_=0;
    double horizon_=0,lastCall_=0,lastCompact_=0,lastJudged_=0;
    bool called_=false,compacted_=false,judged_=false,failed_=false,finished_=false;
};
}
