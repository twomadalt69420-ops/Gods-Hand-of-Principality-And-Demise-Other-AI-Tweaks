#include "ghx_paged_session.hpp"
#include "sha256.hpp"
#include <bit>
#include <algorithm>
#include <vector>
#include <charconv>
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>
using namespace gh;
static uint64_t number(std::string_view text) {
    uint64_t n=0;auto p=std::from_chars(text.data(),text.data()+text.size(),n);
    if(p.ec!=std::errc{}||p.ptr!=text.data()+text.size()||!n)throw std::runtime_error("expected positive integer");
    return n;
}
int main(int argc,char** argv) {
    try {
        if(argc<2){std::cerr<<"usage: ghx-paged-play FILE [--seek-ms N] [--step-ms N] [--max-active N] [--max-notes N] [--page-records N] [--max-steps N] [--admission-only] [--verify-ordinals] [--verify-timeline] [--verify-admission-digest] [--stream-events] [--event-digest] [--adaptive-lookahead] [--gameplay-index-bytes N] [--section-metadata-mib N] [--disk-sections] [--validation-workers N] [--validation-buffer-mib N]\n";return 2;}
        GhxPagingConfig p;uint64_t step=4,maxSteps=10000000;
        double begin=-1000;bool seek=false,admissionOnly=false,streamEvents=false,eventDigest=false,verifyOrdinals=false,verifyTimeline=false,verifyAdmissionDigest=false;
        for(int i=2;i<argc;++i) {
            std::string_view opt=argv[i];
            if(opt=="--admission-only"){admissionOnly=true;continue;}
            if(opt=="--disk-sections"){p.sourceOptions.diskSectionTimeline=true;continue;}
            if(opt=="--verify-ordinals"){verifyOrdinals=true;continue;}
            if(opt=="--verify-timeline"){verifyTimeline=true;continue;}
            if(opt=="--verify-admission-digest"){verifyAdmissionDigest=true;continue;}
            if(opt=="--stream-events"){streamEvents=true;continue;}
            if(opt=="--event-digest"){eventDigest=true;continue;}
            if(opt=="--adaptive-lookahead"){p.adaptiveLookAhead=true;continue;}
            if(i+1==argc)throw std::runtime_error("missing option value");
            if(opt=="--gameplay-index-bytes"){
                std::string_view v=argv[++i];auto n=v=="0"?0:number(v);
                if(n>SIZE_MAX)throw std::runtime_error("gameplay index budget exceeds native size");
                p.sourceOptions.gameplayIndexBytes=size_t(n);continue;
            }
            if(opt=="--seek-ms") {
                std::string v=argv[++i];size_t pos=0;begin=std::stod(v,&pos);
                if(pos!=v.size()||!std::isfinite(begin))throw std::runtime_error("invalid seek time");
                seek=true;continue;
            }
            auto n=number(argv[++i]);
            if(opt=="--step-ms"&&n<=1000)step=n;
            else if(opt=="--max-active"&&n<=UINT32_MAX)p.maxActiveNotes=size_t(n);
            else if(opt=="--max-notes")p.sourceOptions.maxNotes=n;
            else if(opt=="--validation-workers"&&n>=1&&n<=4)p.sourceOptions.validationWorkers=unsigned(n);
            else if(opt=="--validation-buffer-mib"&&n>=16&&n<=256)p.sourceOptions.validationBufferBytes=size_t(n)<<20;
            else if(opt=="--section-metadata-mib"&&n<=SIZE_MAX/(1u<<20))p.sourceOptions.sectionMetadataBytes=size_t(n)*(1u<<20);
            else if(opt=="--page-records"&&n<=65536)p.maxPageNotes=size_t(n);
            else if(opt=="--max-steps")maxSteps=n;
            else throw std::runtime_error("unknown option or invalid limit");
        }
        if((verifyOrdinals||verifyTimeline||verifyAdmissionDigest)&&!admissionOnly)throw std::runtime_error("verification options require --admission-only");
        if(admissionOnly){
            auto t0=std::chrono::steady_clock::now();
            GhxGameplaySource source(argv[1],"Normal",true,p.sourceOptions,p.maxPageNotes);
            if(!source.chronological())throw std::runtime_error("unordered gameplay chart");
            auto t1=std::chrono::steady_clock::now();
            std::vector<uint64_t> checked;
            if(verifyOrdinals&&source.count()){
                checked={0,source.count()-1};
                for(uint64_t id:{uint64_t(UINT32_MAX)-1,uint64_t(UINT32_MAX),uint64_t(UINT32_MAX)+1})
                    if(id<source.count())checked.push_back(id);
                std::sort(checked.begin(),checked.end());
                checked.erase(std::unique(checked.begin(),checked.end()),checked.end());
                for(auto id:checked){
                    auto row=source.seekOrdinal(id);
                    if(source.currentPage().at(row).id!=id)throw std::runtime_error("physical ordinal verification failed");
                }
            }
            std::string timingDigest;
            size_t samples=0;
            if(verifyTimeline){
                Sha256 hash;
                auto u64=[&](uint64_t x){uint8_t b[8];for(unsigned j=0;j<8;++j)b[j]=uint8_t(x>>(8*j));hash.update(b,8);};
                auto real=[&](double x){u64(std::bit_cast<uint64_t>(x));};
                const auto& meta=source.metadata();const auto n=meta.sectionCount();
                const auto stride=std::max<uint64_t>(1,n/1024);
                auto sample=[&](uint64_t i){
                    const auto s=meta.sectionInfo(i);
                    u64(i);real(s.timeMs);real(s.beats);real(s.bpm);u64(s.mustHit);u64(s.gf);u64(s.alt);
                    for(double ms:{s.timeMs-0.125,s.timeMs,s.timeMs+0.125}){
                        real(ms);u64(uint64_t(meta.sectionAt(ms)));u64(meta.focusAt(ms));real(meta.bpmAt(ms));
                        const auto beat=meta.beatAt(ms);real(beat);real(meta.msAtBeat(beat));real(meta.beatsSinceTempoChange(ms));
                    }
                    ++samples;
                };
                for(uint64_t i=0;i<n;i+=stride)sample(i);
                if(n&&(n-1)%stride)sample(n-1);
                timingDigest=hash.finishHex();
            }
            std::cout<<"{\"verified_notes\":"<<source.count()<<",\"index_pages\":"<<source.indexPages()
                     <<",\"sections\":"<<source.metadata().sectionCount()
                     <<",\"disk_sections\":"<<(source.metadata().sectionTimeline?"true":"false")
                     <<",\"timeline_samples\":"<<samples<<",\"timeline_sha256\":\""<<timingDigest<<"\""
                     <<",\"admission_sha256\":\""<<(verifyAdmissionDigest?source.admissionDigest():std::string{})<<"\""
                     <<",\"validation_workers\":"<<p.sourceOptions.validationWorkers
                     <<",\"validation_buffer_bytes\":"<<p.sourceOptions.validationBufferBytes
                     <<",\"disk_backed\":"<<(source.diskBackedIndex()?"true":"false")
                     <<",\"index_seconds\":"<<std::chrono::duration<double>(t1-t0).count()<<",\"verified_ordinals\":[";
            for(size_t i=0;i<checked.size();++i){if(i)std::cout<<',';std::cout<<checked[i];}
            std::cout<<"]}\n";
            return 0;
        }
        SessionConfig cfg;cfg.botplay=true;cfg.practice=seek;
        auto t0=std::chrono::steady_clock::now();GhxPagedSession session(argv[1],cfg,p);
        auto t1=std::chrono::steady_clock::now();
        size_t crossing=0;
        if(seek){session.seekPractice(begin,cfg);crossing=session.crossingAt(begin).size();}
        double end=std::max(begin,session.metadata().lengthMs+1000);
        if(!std::isfinite(end)||end-begin>double(maxSteps-1)*double(step))throw std::runtime_error("simulation step budget exceeded");
        uint64_t steps=0,eventCount=0;size_t peakQueued=0;
        double frame=begin;Sha256 eventHash;
        auto hash64=[&](uint64_t x){uint8_t b[8];for(unsigned i=0;i<8;++i)b[i]=uint8_t(x>>(8*i));eventHash.update(b,8);};
        auto countEvent=[&](const GameEvent& event){
            if(event.stack!=1||eventCount==UINT64_MAX)throw std::runtime_error("invalid individual event or event counter overflow");
            ++eventCount;
            if(eventDigest){
                // Canonical LE fields, no struct padding or native ABI.
                hash64(std::bit_cast<uint64_t>(frame));hash64(event.type);hash64(event.lane);hash64(event.rating);
                hash64(std::bit_cast<uint64_t>(event.time));hash64(std::bit_cast<uint64_t>(event.errMs));
                hash64(std::bit_cast<uint64_t>(event.length));hash64(event.flags);hash64(event.noteType);hash64(event.id);hash64(event.stack);
            }
        };
        for(double t=begin;t<=end;t+=double(step)) {
            if(++steps>maxSteps)throw std::runtime_error("simulation step budget exceeded");
            frame=t;
            if(streamEvents)session.updateStreaming(t,countEvent);
            else {session.update(t);peakQueued=std::max(peakQueued,session.session().events.size());
                for(const auto& event:session.session().events)countEvent(event);
                session.clearEvents();}
        }
        if(!session.allResolved()||session.loadedNotes()+session.skippedNotes()!=session.metadata().rawNoteCount.sat64())
            throw std::runtime_error("simulation incomplete");
        auto t2=std::chrono::steady_clock::now();auto& s=session.session();
        std::cout<<"{\"verified_notes\":"<<session.metadata().rawNoteCount.sat64()<<",\"loaded_notes\":"<<session.loadedNotes()
                 <<",\"skipped_notes\":"<<session.skippedNotes()<<",\"crossing_sustains\":"<<crossing<<",\"peak_active_notes\":"<<session.peakActiveNotes()
                 <<",\"event_sha256\":\""<<(eventDigest?eventHash.finishHex():std::string())<<"\""
                 <<",\"individual_events\":"<<eventCount<<",\"peak_queued_events\":"<<peakQueued<<",\"lookahead_limits\":"<<session.lookAheadLimits()<<",\"page_record_limit\":"<<p.maxPageNotes<<",\"score\":\""<<s.score.str()<<"\",\"judged\":\""<<s.judged().str()
                 <<"\",\"misses\":\""<<s.misses.str()<<"\",\"opponent_hits\":\""<<s.opponentHits.str()
                 <<"\",\"index_seconds\":"<<std::chrono::duration<double>(t1-t0).count()
                 <<",\"simulation_seconds\":"<<std::chrono::duration<double>(t2-t1).count()<<"}\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<"GHX paged gameplay: "<<e.what()<<'\n';return 1;}
}
