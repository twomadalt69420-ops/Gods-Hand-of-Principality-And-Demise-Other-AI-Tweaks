#pragma once
#include "ghx_paged.hpp"
#include "session.hpp"
namespace gh {
struct GhxPagingConfig {
    double lookAheadMs=2000,retentionMs=500,compactIntervalMs=250;
    size_t maxActiveNotes=2000000,maxPageNotes=8192;
    GhxPageOptions sourceOptions{};
    bool extraKeys=true;
    // Opt-in: preserve judgment horizon, but allow a shorter visual lookahead.
    bool adaptiveLookAhead=false;
};
class GhxPagedSession {
public:
    GhxPagedSession(const std::string& path,const SessionConfig& config={},const GhxPagingConfig& paging={});
    // Adopt a background-prepared source and use the exact Session owned by PlayState.
    GhxPagedSession(std::unique_ptr<GhxGameplaySource> source,Session& target,
                    const SessionConfig& config,const GhxPagingConfig& paging);
    ~GhxPagedSession();
    void restart(const SessionConfig& config);
    // New practice attempt: skip earlier heads unjudged, no synthetic sustain hit.
    void seekPractice(double songMs,const SessionConfig& config);
    uint64_t skippedNotes() const {return skipped_;}
    std::vector<GhxPageNote> crossingAt(double target,size_t maxRecords=65536) {return source_->crossingAt(target,maxRecords);}
    // One in-memory checkpoint. Save after consuming events; restores exact
    // Session state, not graphics/audio/scripts. Replaces previous checkpoint.
    void saveCheckpoint();
    double restoreCheckpoint();
    bool hasCheckpoint() const {return bool(checkpoint_);}
    void clearCheckpoint();
    // Timestamped inputs may precede the already prepared frame clock.
    void pressAt(int lane,double eventMs,double frameMs);
    void releaseAt(int lane,double eventMs,double frameMs);
    void update(double songMs);
    void updateStreaming(double songMs,const Session::EventVisitor& visitor);
    void press(int lane,double songMs);
    void release(int lane,double songMs);
    const Session& session() const {return session_;}
    const Chart& metadata() const {return source_->metadata();}
    uint64_t loadedNotes() const {return loaded_;}
    size_t activeNotes() const {return session_.pagedResidentNotes();}
    size_t peakActiveNotes() const {return peak_;}
    size_t cachedNotes() const {return source_->cachedNotes();}
    uint64_t lookAheadLimits() const {return lookAheadLimits_;}
    bool failed() const {return failed_;}
    bool allResolved() const {return !failed_ && session_.allResolved();}
    void clearEvents() {session_.events.clear();}
private:
    void prepare(double songMs);
    GhxPagingConfig options_;
    std::unique_ptr<GhxGameplaySource> source_;
    std::unique_ptr<Session> owned_;
    Session& session_;
    const std::vector<GhxPageNote>* page_=nullptr;
    size_t row_=0,peak_=0;
    uint64_t loaded_=0,skipped_=0,lookAheadLimits_=0;
    struct Checkpoint;
    std::unique_ptr<Checkpoint> checkpoint_;
    double horizon_=0,requiredHorizon_=0,lastCall_=0,lastCompact_=0,lastJudged_=0;
    bool called_=false,compacted_=false,judged_=false,failed_=false,finished_=false;
};
}
