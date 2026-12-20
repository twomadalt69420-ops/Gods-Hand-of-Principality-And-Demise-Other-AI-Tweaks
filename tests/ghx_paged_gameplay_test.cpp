#include "ghx_paged_session.hpp"
#include "ghx_page_index.hpp"
#include "ghx_view.hpp"
#include "ghx_lane_batch.hpp"
#include "ghx_script_window.hpp"
#include "ghx_psych_policy.hpp"
#include "chart_stream.hpp"
#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>
using namespace gh;
static void check(bool b,const char* msg){if(!b)throw std::runtime_error(msg);}
// Virtual timeline regression: exercise ordinals beyond signed 32-bit
// without allocating or writing billions of physical sections.
class LargeOrdinalTimeline final : public ChartSectionTimeline {
public:
    static constexpr int64_t high = int64_t(UINT32_MAX) + 17;
    uint64_t size() const noexcept override { return uint64_t(high + 1); }
    SectionInfo section(uint64_t index) const override {
        if(index>=size())throw std::out_of_range("synthetic section");
        SectionInfo result;result.mustHit=index==uint64_t(high);return result;
    }
    bool crossFade(uint64_t index) const override { return index==uint64_t(high); }
    int64_t at(double ms) const override { return ms<0?-1:ms<1?0:high; }
    TempoPoint tempoAt(double) const override { return {0,120,0}; }
    TempoPoint tempoAtBeat(double) const override { return {0,120,0}; }
};
static void testLargeSectionOrdinal(){
    Chart c;c.sectionTimeline=std::make_shared<LargeOrdinalTimeline>();
    check(c.sectionAt(-1)==-1 && c.sectionAt(0)==0 &&
          c.sectionAt(1)==LargeOrdinalTimeline::high,"64-bit section ordinal");
    check(c.sectionInfo(uint64_t(c.sectionAt(1))).mustHit &&
          c.focusAt(1)==1 && c.focusAt(0)==0 &&
          c.sectionTimeline->crossFade(uint64_t(c.sectionAt(1))),"64-bit section dispatch");
    c.mirror();check(c.focusAt(1)==0 && c.sectionAt(1)==LargeOrdinalTimeline::high,
          "64-bit section mirror");
}
static void same(const Session& a,const Session& b) {
    check(a.score==b.score && a.combo==b.combo && a.maxCombo==b.maxCombo &&
          a.counts==b.counts && a.misses==b.misses && a.opponentHits==b.opponentHits &&
          a.totalPlayerNotes==b.totalPlayerNotes && a.totalOpponentNotes==b.totalOpponentNotes &&
          std::abs(a.health-b.health)<1e-10 && a.dead==b.dead,"judgement mismatch");
    check(a.events.size()==b.events.size(),"event count mismatch");
    for(size_t i=0;i<a.events.size();++i) {
        const auto& x=a.events[i];const auto& y=b.events[i];
        check(x.type==y.type&&x.lane==y.lane&&x.rating==y.rating&&x.time==y.time&&
              x.errMs==y.errMs&&x.length==y.length&&x.flags==y.flags&&x.noteType==y.noteType&&
              x.stack==y.stack,"event mismatch");
    }
}
static void run(const std::string& path,bool manual,bool large=false) {
    Chart chart;std::string err;
    if(!loadChartFile(path,"Normal",chart,err))throw std::runtime_error(err);
    SessionConfig cfg;cfg.practice=true;cfg.botplay=!manual;
    Session full;full.init(chart,cfg);
    GhxPagingConfig p;p.lookAheadMs=manual?0:1000;p.retentionMs=100;p.compactIntervalMs=50;
    p.maxPageNotes=manual?1:127;p.maxActiveNotes=large?4096:32;
    GhxPagedSession page(path,cfg,p);
    for(double t=-1000;t<=chart.lengthMs+1000;t+=5) {
        if(manual) {
            if(t==100){full.press(0,t);page.press(0,t);full.press(0,t);page.press(0,t);}
            if(t==105){full.release(0,t);page.release(0,t);}
            if(t==200){full.press(1,t);page.press(1,t);}
            if(t==230){full.release(1,t);page.release(1,t);}
            if(t==350){full.press(2,t);page.press(2,t);}
            if(t==355){full.release(2,t);page.release(2,t);}
        }
        full.update(t);page.update(t);same(full,page.session());full.events.clear();page.clearEvents();
    }
    check(full.allResolved()&&page.allResolved(),"incomplete gameplay");
    check(page.loadedNotes()==chart.rawNoteCount.sat64(),"missing physical record");
    if(large)check(page.peakActiveNotes()<chart.notes.size()/2,"compaction not exercised");
    if(manual)check(page.session().misses.isZero(),"manual notes missed");
    std::cout<<"equivalent records="<<page.loadedNotes()<<" peak_active="<<page.peakActiveNotes()
             <<" score="<<page.session().score.str()<<'\n';
}
int main(int argc,char** argv) {
    // Flush diagnostics before a possible OS-level failure (notably MSVC).
    std::cout<<std::unitbuf;std::cerr<<std::unitbuf;
    try {
        check(argc==2,"expected fixture directory");
        testLargeSectionOrdinal();
        auto dir=std::filesystem::path(argv[1]);auto path=[&](const char* n){return(dir/n).string();};
        run(path("plain.ghx"),false);run(path("indexed.ghx"),false);run(path("empty.ghx"),false);
        for(const char* name:{"loose-autochart/Loose-autochart-hard.ghx","loose-autochart/Loose-autochart-normal.ghx"}){
            GhxGameplaySource marked(path(name),"AutoChart",true,{},2);
            check(marked.metadata().autoCharted && marked.metadata().preserveIndividualNotes,
                  "paged metadata lost AutoChart provenance");
        }
        check(!GhxGameplaySource(path("plain.ghx")).metadata().autoCharted,"unmarked GHX tagged as AutoChart");
        run(path("rev3.ghx"),false);run(path("rev3-unindexed.ghx"),false);
        run(path("rev8-base4-g16.ghx"),false);run(path("rev8-base5-g64.ghx"),false);
        run(path("gameplay.ghx"),false,true);run(path("indexed.ghx"),true);
        for(const char* name:{"dense.ghx","corrupt.ghx","wrong-index.ghx","unsupported.ghx"}) {
            bool refused=false;try{GhxPagedSession bad(path(name));}catch(const std::runtime_error&){refused=true;}
            check(refused,"invalid or unsorted chart accepted");
        }
        {GhxPagingConfig p;p.maxActiveNotes=1;p.maxPageNotes=2;GhxPagedSession s(path("indexed.ghx"),{},p);
         bool refused=false;try{s.update(0);}catch(const std::runtime_error&){refused=true;}
         check(refused&&s.failed()&&!s.allResolved(),"budget failure not fatal");}
        {GhxPagedSession s(path("indexed.ghx"));s.update(0);bool refused=false;
         try{s.update(-1);}catch(const std::runtime_error&){refused=true;}check(refused&&s.failed(),"backwards time");}
        // Adaptive lookahead defers only optional future notes; preserve all
        // physical judgements and event order across many small frames.
        {Chart chart;std::string err;check(loadChartFile(path("adaptive.ghx"),"Normal",chart,err),"adaptive fixture");
         SessionConfig cfg;cfg.botplay=true;cfg.practice=true;
         Session full;full.init(chart,cfg);
         GhxPagingConfig p;p.lookAheadMs=5000;p.retentionMs=0;p.maxActiveNotes=2;p.maxPageNotes=1;p.adaptiveLookAhead=true;
         GhxPagedSession adaptive(path("adaptive.ghx"),cfg,p);
         for(double time=-1000;time<=9000;time+=10){
             full.update(time);adaptive.update(time);same(full,adaptive.session());
             full.events.clear();adaptive.clearEvents();
         }
         check(adaptive.allResolved()&&adaptive.loadedNotes()==8&&adaptive.lookAheadLimits()>0&&adaptive.peakActiveNotes()<=2,"adaptive exact bounded gameplay");
         p.adaptiveLookAhead=false;GhxPagedSession strict(path("adaptive.ghx"),cfg,p);
         bool refused=false;try{strict.update(-1000);}catch(const std::runtime_error&){refused=true;}
         check(refused&&strict.failed(),"strict lookahead cap changed");}
        {GhxPagingConfig p;p.maxActiveNotes=1;p.maxPageNotes=1;p.adaptiveLookAhead=true;
         GhxPagedSession s(path("indexed.ghx"),{},p);
         bool refused=false;try{s.update(100);}catch(const std::runtime_error&){refused=true;}
         check(refused&&s.failed(),"adaptive silently omitted required coincident heads");}
        // Same Session instance as the renderer, adopted from a prepared source.
        {Session target;SessionConfig cfg;cfg.practice=true;
         GhxPagingConfig p;p.maxPageNotes=1;p.lookAheadMs=500;p.retentionMs=500;
         auto source=std::make_unique<GhxGameplaySource>(path("indexed.ghx"),"Hard",true,p.sourceOptions,p.maxPageNotes);
         GhxPagedSession page(std::move(source),target,cfg,p);
         check(&page.session()==&target && page.metadata().notes.empty(),"adoption retained full chart or wrong Session");
         page.update(95);page.pressAt(0,100,105);page.pressAt(0,100,105);page.releaseAt(0,105,105);
         check(target.judged()==Count(2),"timestamped duplicate input failed");
         page.restart(cfg);check(target.judged().isZero() && page.loadedNotes()==0,"restart retains old judgement");
         page.update(95);page.pressAt(0,100,105);
         check(target.events.size()==1&&target.events[0].id==0,"restart changed physical identity");}
        {Chart c;
         check(!ghxScriptOptIn(c),"scripts enabled by default");
         c.songExtras.emplace_back("ghxPagedScripts","true");
         check(ghxScriptOptIn(c)&&ghxNeedsPsych(c),"script opt-in missing");
         psych::ChartEvent e;e.name="Change Scroll Speed";e.v1="0.5";e.v2="0.25";
         c.events.push_back(e);
         check(ghxMinScrollMultiplier(c)==0.5,"minimum scroll multiplier");
         e.name="Change Note Multiplier";e.v1="2";c.events.push_back(e);
         bool refused=false;try{ghxMinScrollMultiplier(c);}catch(const std::runtime_error&){refused=true;}
         check(refused,"multiplier not rejected");c.events.pop_back();
         e.name="Set Property";c.events.push_back(e);refused=false;
         try{ghxMinScrollMultiplier(c);}catch(const std::runtime_error&){refused=true;}
         check(refused,"arbitrary event not rejected");}
        // Admission statistics are derived in a single verified traversal.
        // Compare both the actual mapped records and the independent resident
        // engine import, including key inference, asymmetric sides and mines.
        for(auto name:{"mapping-normal.ghx","mapping-v1.ghx","mapping-asymmetric.ghx","mapping-inferred.ghx","rev4.ghx","rev5-entropy.ghx"}){
            for(bool extra:{false,true}){
                GhxGameplaySource source(path(name),"Normal",extra,{},2);
                check(source.stats().decodedBlocks==0,"admission decoded query pages");
                Chart reference;std::string err;
                check(loadChartFile(path(name),"Normal",reference,err,{},0,extra),"resident reference");
                const auto& meta=source.metadata();
                check(meta.keys==reference.keys&&meta.playerNotes==reference.playerNotes&&meta.opponentNotes==reference.opponentNotes&&meta.lengthMs==reference.lengthMs,"admission resident metadata mismatch");
                Count sides[2],normal[2];double length=0;uint64_t id=0;
                while(!source.done())for(const auto& item:source.next()){
                    check(item.id==id++,"admission physical order");
                    const auto& n=item.note;++sides[n.side];if(n.kind==kNormal)++normal[n.side];
                    length=std::max(length,n.time+double(n.length));
                }
                check(id==source.count()&&sides[0]==meta.opponentNotes&&sides[1]==meta.playerNotes&&length==meta.lengthMs,"admission mapped totals");
                check(normal[0]==source.normalOpponentNotes()&&normal[1]==source.normalPlayerNotes(),"admission mapped normal totals");
            }
        }
        // Compare paged metadata to the independently parsed flat chart.
        // Section tempo, camera focus, flags, extras and note identities
        // must agree even when the sections are not in the root manifest.
        for(auto pair:std::vector<std::pair<std::string,std::string>>{
            {"mapping-normal.ghx","mapping-normal-rev6.ghx"},
            {"mapping-v1.ghx","mapping-v1-rev6.ghx"},
            {"mapping-asymmetric.ghx","mapping-asymmetric-rev6.ghx"},
            {"mapping-inferred.ghx","mapping-inferred-rev6.ghx"},
            {"mapping-rich.ghx","mapping-rich-rev6.ghx"},
            {"rev5-entropy.ghx","rev7.ghx"}}){
            for(bool extra:{false,true}){
                GhxGameplaySource flat(path(pair.first.c_str()),"Normal",extra,{},2);
                GhxGameplaySource paged(path(pair.second.c_str()),"Normal",extra,{},2);
                const auto& a=flat.metadata();const auto& b=paged.metadata();
                check(a.keys==b.keys&&a.sideKeys[0]==b.sideKeys[0]&&a.sideKeys[1]==b.sideKeys[1]&&a.lengthMs==b.lengthMs&&a.rawNoteCount==b.rawNoteCount&&a.playerNotes==b.playerNotes&&a.opponentNotes==b.opponentNotes,"paged metadata stats");
                check(a.sections.size()==b.sections.size()&&a.tempo.size()==b.tempo.size()&&a.focus.size()==b.focus.size()&&a.events.size()==b.events.size(),"paged metadata shape");
                for(size_t i=0;i<a.sections.size();++i){
                    const auto& x=a.sections[i];const auto& y=b.sections[i];
                    check(x.timeMs==y.timeMs&&x.mustHit==y.mustHit&&x.gf==y.gf&&x.alt==y.alt&&x.beats==y.beats&&x.bpm==y.bpm&&x.extras==y.extras,"paged section fields");
                }
                for(size_t i=0;i<a.tempo.size();++i)check(a.tempo[i].timeMs==b.tempo[i].timeMs&&a.tempo[i].bpm==b.tempo[i].bpm&&a.tempo[i].beat==b.tempo[i].beat,"paged tempo");
                for(size_t i=0;i<a.focus.size();++i)check(a.focus[i].timeMs==b.focus[i].timeMs&&a.focus[i].side==b.focus[i].side,"paged focus");
                check(flat.normalPlayerNotes()==paged.normalPlayerNotes()&&flat.normalOpponentNotes()==paged.normalOpponentNotes(),"paged normal counts");
                while(!flat.done()){
                    auto& x=flat.next();auto& y=paged.next();check(x.size()==y.size(),"paged row count");
                    for(size_t i=0;i<x.size();++i){const auto& m=x[i].note;const auto& n=y[i].note;
                        check(x[i].id==y[i].id&&m.time==n.time&&m.length==n.length&&m.side==n.side&&m.lane==n.lane&&m.kind==n.kind&&m.flags==n.flags&&m.type==n.type,"paged mapped record");}
                }
                check(paged.done(),"paged termination");
            }
        }
        {GhxPageOptions small;small.sectionMetadataBytes=1;bool refused=false;
         try{GhxGameplaySource bad(path("rev6.ghx"),"Normal",true,small);}catch(const std::runtime_error&){refused=true;}
         check(refused,"section metadata budget");
         refused=false;try{GhxGameplaySource bad(path("rev7-corrupt-unused.ghx"));}catch(const std::runtime_error&){refused=true;}
         check(refused,"corrupt unused page admitted to gameplay");}
        // Native disk indices match resident timing and note mapping; chart
        // copies retain the same immutable index, including checkpoint use.
        for(auto name:{"mapping-native-rev6.ghx","mapping-asymmetric-rev6.ghx","mapping-rich-rev6.ghx","rev7.ghx"}){
            GhxPageOptions disk;disk.diskSectionTimeline=true;disk.sectionMetadataBytes=1;
            GhxGameplaySource resident(path(name),"Normal",true,{},2),paged(path(name),"Normal",true,disk,2);
            const auto& a=resident.metadata();Chart b=paged.metadata();
            check(b.sectionTimeline&&b.sections.empty()&&b.tempo.empty()&&b.focus.empty()&&a.sectionCount()==b.sectionCount(),"disk timeline shape");
            for(size_t i=0;i<a.sectionCount();++i){
                auto x=a.sectionInfo(i),y=b.sectionInfo(i);
                check(x.timeMs==y.timeMs&&x.mustHit==y.mustHit&&x.gf==y.gf&&x.alt==y.alt&&x.beats==y.beats&&x.bpm==y.bpm,"disk section fields");
            }
            for(double ms=-100;ms<15000;ms+=37.25){
                check(a.sectionAt(ms)==b.sectionAt(ms)&&a.bpmAt(ms)==b.bpmAt(ms)&&a.beatAt(ms)==b.beatAt(ms)&&a.beatsSinceTempoChange(ms)==b.beatsSinceTempoChange(ms)&&a.focusAt(ms)==b.focusAt(ms),"disk timing");
                const auto beat=a.beatAt(ms);check(a.msAtBeat(beat)==b.msAtBeat(beat),"disk inverse timing");
            }
            for(size_t i=0;i<a.sectionCount();++i){auto ms=a.sections[i].timeMs;check(a.sectionAt(ms)==b.sectionAt(ms)&&a.beatAt(ms)==b.beatAt(ms)&&a.bpmAt(ms)==b.bpmAt(ms),"disk exact section boundary");}
            // Reverse, repeated and nonmonotone queries must not reuse
            // an interval from a different section or tempo change.
            for(unsigned repeat=0;repeat<3;++repeat)for(size_t i=a.sectionCount();i>0;--i){
                auto boundary=a.sections[i-1].timeMs;
                for(double ms:{boundary+0.125,boundary,boundary-0.125,boundary+0.125}){
                    check(a.sectionAt(ms)==b.sectionAt(ms)&&a.focusAt(ms)==b.focusAt(ms)&&a.bpmAt(ms)==b.bpmAt(ms)&&a.beatAt(ms)==b.beatAt(ms),"disk cached interval");
                    auto beat=a.beatAt(ms);check(a.msAtBeat(beat)==b.msAtBeat(beat),"disk cached inverse");
                }
            }
            while(!resident.done()){
                auto& x=resident.next();auto& y=paged.next();check(x.size()==y.size(),"disk note count");
                for(size_t i=0;i<x.size();++i)check(x[i].id==y[i].id&&x[i].note.flags==y[i].note.flags&&x[i].note.side==y[i].note.side&&x[i].note.lane==y[i].note.lane&&x[i].note.time==y[i].note.time&&x[i].note.length==y[i].note.length,"disk mapped note");
            }
            check(paged.done(),"disk page completion");
            Chart copy=b;copy.mirror();check(copy.focusAt(0)==(b.focusAt(0)^1),"disk mirror copy");
        }
        {GhxPageOptions disk;disk.diskSectionTimeline=true;
         GhxGameplaySource psych(path("songs/ghx-disk-psych/ghx-disk-psych.ghx"),"Normal",true,disk);
         const auto& meta=psych.metadata();
         check(meta.sectionTimeline&&meta.sectionTimeline->crossFade(0)&&!meta.sectionTimeline->crossFade(1),"disk CrossFade flags");
         check(meta.sectionInfo(1).alt&&meta.sectionInfo(2).gf,"disk Psych flags");
         for(auto name:{"rev7-corrupt-unused.ghx","indexed.ghx"}){
            bool rejected=false;try{GhxGameplaySource unsupported(path(name),"Normal",true,disk);}catch(const std::runtime_error&){rejected=true;}
            check(rejected,"unsupported disk section source");
         }}
        // Exact ordinal access is independent of temporal order and
        // does not collapse coincident note heads.
        for(size_t bytes:{size_t(0),size_t(1u<<20)}){
            GhxPageOptions o;o.gameplayIndexBytes=bytes;
            GhxGameplaySource s(path("indexed.ghx"),"Normal",true,o,2);
            for(uint64_t id:{4ULL,0ULL,3ULL,1ULL,2ULL}){
                auto row=s.seekOrdinal(id);
                check(s.currentPage().at(row).id==id,"ordinal lookup");
            }
            bool rejected=false;try{s.seekOrdinal(5);}catch(const std::runtime_error&){rejected=true;}
            check(rejected,"out-of-range ordinal");
            GhxGameplaySource empty(path("empty.ghx"),"Normal",true,o,2);
            rejected=false;try{empty.seekOrdinal(0);}catch(const std::runtime_error&){rejected=true;}
            check(rejected,"empty ordinal lookup");
        }
        // A nonzero in-memory prefix must survive migration to the spool.
        {GhxPageIndex<uint64_t> index(2*sizeof(uint64_t));
         index.append(10);index.append(20);check(!index.diskBacked(),"premature spill");
         index.append(30);index.seal();check(index.diskBacked()&&index.size()==3,"spill index size");
         check(index.at(0)==10&&index.at(1)==20&&index.at(2)==30,"spill prefix lost");
         check(index.partition([](auto x){return x<20;})==1,"spill lower bound");
         const uint64_t high=uint64_t(UINT32_MAX)+7;
         if(index.maxEntries()>high)
             check(index.byteOffset(high)==high*sizeof(uint64_t),"wide disk byte offset");
         bool refused=false;try{index.byteOffset(index.maxEntries());}catch(const std::runtime_error&){refused=true;}
         check(refused,"overflowing disk byte offset");
         refused=false;try{index.at(high);}catch(const std::runtime_error&){refused=true;}
         check(refused,"wide index wrapped into resident prefix");
         static_assert(std::is_same_v<decltype(index.size()),uint64_t>);
         static_assert(std::is_same_v<decltype(index.partition([](auto){return true;})),uint64_t>);}
        // Hierarchical fences and bounded contiguous reads: identical
        // partition counts with duplicate values, random/backward seeks,
        // and forced fence coarsening. Compare against uncached disk I/O.
        {
            constexpr uint64_t n=32771;
            GhxPageIndex<uint64_t> plain(0,0,sizeof(uint64_t));
            GhxPageIndex<uint64_t> fast(0),coarse(5*sizeof(uint64_t),8*sizeof(uint64_t),256);
            for(uint64_t i=0;i<n;++i){plain.append(i/17);fast.append(i/17);coarse.append(i/17);}
            plain.seal();fast.seal();coarse.seal();
            check(coarse.fenceStride()>256,"fence coarsening not exercised");
            for(uint64_t k=0;k<256;++k){
                const uint64_t query=(k*104729+31)%2000;
                for(bool inclusive:{false,true}){
                    const uint64_t expected=std::min(n,(query+uint64_t(inclusive))*17);
                    auto before=[&](uint64_t x){return inclusive?x<=query:x<query;};
                    check(plain.partition(before)==expected&&fast.partition(before)==expected&&coarse.partition(before)==expected,
                          "hierarchical exact partition");
                }
            }
            check(fast.diskReadCalls()*4<plain.diskReadCalls(),"hierarchical disk reads not reduced");
            check(coarse.at(n-1)==(n-1)/17&&coarse.at(0)==0&&coarse.at(257)==257/17,"block cache random access");
            check(fast.partition([](auto){return false;})==0&&fast.partition([](auto){return true;})==n,
                  "hierarchical extreme prefix");
            GhxPageIndex<uint64_t> empty(0);empty.seal();
            check(empty.partition([](auto){return true;})==0,"empty hierarchical index");
            GhxPageIndex<uint64_t> equal(0,2*sizeof(uint64_t),32);
            for(unsigned i=0;i<2049;++i)equal.append(7);
            equal.seal();
            check(equal.partition([](auto x){return x<7;})==0&&equal.partition([](auto x){return x<=7;})==2049,
                  "duplicate fence boundary");
            std::cout<<"hierarchical disk reads: "<<fast.diskReadCalls()<<" vs "<<plain.diskReadCalls()<<'\n';
        }
        // Cross-block page boundaries must match admission's physical cursors.
        for(auto name:{"plain.ghx","indexed.ghx","rev3.ghx","rev3-unindexed.ghx"}){
            for(size_t rows:{1u,2u,5u,6u}){
                GhxGameplaySource src(path(name),"Normal",true,{},rows);
                check(src.indexPages()==(5+rows-1)/rows,"fused admission page count");
                uint64_t id=0;while(!src.done())for(const auto& n:src.next())check(n.id==id++,"fused admission ordinal");
                check(id==5,"fused admission lost note");
                for(size_t i=0;i<src.indexPages();++i)check(src.restorePage(i).front().id==i*rows,"fused admission restore");
            }
        }
        // Force a disk-backed gameplay index, independently of temporal budget.
        {GhxPageOptions opt;opt.gameplayIndexBytes=0;
         GhxGameplaySource s(path("rev3.ghx"),"Normal",true,opt,1);
         check(s.diskBackedIndex()&&s.indexPages()==5,"disk index not exercised");
         auto& first=s.next();check(first.size()==1&&first[0].id==0,"disk index first record");
         check(s.seek(100)==0&&s.currentPage()[0].id==0,"disk index duplicate seek");
         check(s.restorePage(1)[0].id==1,"disk index duplicate restore");
         auto crossing=s.crossingAt(201);check(crossing.size()==1&&crossing[0].id==2,"disk index crossing");
         check(s.currentPage()[0].id==1,"disk index crossing disturbed cursor");
         s.restart();check(s.next()[0].id==0,"disk index restart");
         check(s.seek(9999)==1&&s.currentPage()[0].id==4,"disk index seek beyond end");}
        // Seek to a duplicated head (inclusive), then after the final head.
        {SessionConfig cfg;cfg.botplay=true;cfg.practice=true;GhxPagingConfig p;p.maxPageNotes=1;p.lookAheadMs=0;
         GhxPagedSession s(path("indexed.ghx"),cfg,p);
         s.seekPractice(100,cfg);check(s.skippedNotes()==0,"seek omitted duplicate boundary");
         s.update(100);check(s.session().judged()==Count(2),"seek duplicate judgment");
         s.clearEvents();s.seekPractice(201,cfg);check(s.skippedNotes()==3,"seek prefix count");
         auto crossing=s.crossingAt(201);check(crossing.size()==1&&crossing[0].id==2,"crossing sustain lost");
         check(s.crossingAt(200).empty()&&s.crossingAt(225).empty(),"crossing boundary");
         check(s.session().judged().isZero(),"seek did not reset score");
         s.update(1000);check(s.allResolved()&&s.loadedNotes()==2&&s.session().judged()==Count(1),"seek suffix judgment");
         s.seekPractice(10000,cfg);s.update(10000);check(s.allResolved()&&s.skippedNotes()==5&&s.loadedNotes()==0,"seek beyond end");}
        // Restore a long sustain and overlapping holds after compaction, then replay
        // exactly the same frame sequence and compare the entire judgment trace.
        {SessionConfig cfg;cfg.botplay=true;cfg.practice=true;GhxPagingConfig p;
         p.maxPageNotes=127;p.lookAheadMs=1000;p.retentionMs=100;p.compactIntervalMs=50;
         GhxPagedSession s(path("gameplay.ghx"),cfg,p);
         for(double t=-1000;t<=1000;t+=5){s.update(t);s.clearEvents();}
         check(s.session().isHolding(1,0),"checkpoint fixture lacks active hold");
         s.saveCheckpoint();auto id=s.loadedNotes();auto score=s.session().score;
         auto crossing=s.crossingAt(15000);check(!crossing.empty()&&crossing.front().id==0,"long crossing sustain");
         for(double t=1005;t<=25000;t+=5){s.update(t);s.clearEvents();}
         auto expected=std::make_unique<Session>(s.session());
         check(s.restoreCheckpoint()==1000&&s.loadedNotes()==id&&s.session().score==score&&s.session().isHolding(1,0),"checkpoint state mismatch");
         for(double t=1005;t<=25000;t+=5){s.update(t);s.clearEvents();}
         same(*expected,s.session());s.clearCheckpoint();check(!s.hasCheckpoint(),"checkpoint release");
         std::cout<<"GHX seek and checkpoint replay passed\n";}
        // Dense sustain completion and manual release must emit each
        // physical identity once, in the engine's original stable order.
        {constexpr uint64_t n=20000,base=(uint64_t(1)<<40);
         Chart meta;meta.preserveIndividualNotes=true;SessionConfig cfg;cfg.botplay=true;cfg.practice=true;
         Session s;s.initPaged(meta,cfg,Count(n),Count());
         Note note;note.side=1;note.time=100;note.length=1000;
         for(uint64_t i=0;i<n;++i)s.appendPaged(note,base+i);
         s.finishPagedInput();s.update(100);
         check(s.events.size()==n&&s.judged()==Count(n),"dense sustain hits");
         for(uint64_t i=0;i<n;++i)check(s.events[i].id==base+i&&s.events[i].type==GameEvent::PlayerHit&&s.events[i].stack==1,"dense sustain hit identities");
         s.events.clear();s.update(1100);
         check(s.events.size()==n&&s.events[0].id==base+n-1,"active sustain completes first");
         for(uint64_t i=1;i<n;++i)check(s.events[i].id==base+i-1&&s.events[i].type==GameEvent::HoldDone,"dense background completion order");
         s.events.clear();s.compactPaged(1101);check(s.allResolved()&&s.pagedResidentNotes()==0,"dense completion compaction");
         cfg.botplay=false;cfg.ezSpam=true;s.initPaged(meta,cfg,Count(n),Count());
         for(uint64_t i=0;i<n;++i)s.appendPaged(note,base+i);
         s.finishPagedInput();s.press(0,100);check(s.events.size()==n,"dense manual hits");s.events.clear();
         s.release(0,200);check(s.events.size()==n&&s.misses==Count(n),"dense manual release count");
         for(uint64_t i=0;i<n;++i)check(s.events[i].id==base+i&&s.events[i].type==GameEvent::HoldDrop,"dense manual release order");
         s.events.clear();s.update(1101);check(s.events.empty()&&s.allResolved(),"released sustain double completion");
         std::cout<<"dense sustain completion/release: "<<n<<" individual records passed\n";}
        // Repeated manual presses of coincident physical records without
        // a frame update: each press finds the next pending identity.
        {constexpr uint64_t n=20000,base=(uint64_t(1)<<40);
         Chart meta;meta.preserveIndividualNotes=true;SessionConfig cfg;cfg.practice=true;
         Session s;s.initPaged(meta,cfg,Count(n+1),Count());
         Note note;note.side=1;note.time=-1000;s.appendPaged(note,base);
         note.time=100;for(uint64_t i=1;i<=n;++i)s.appendPaged(note,base+i);
         s.finishPagedInput();
         // The expired pending prefix is not discarded by input search.
         s.press(0,100);check(s.events.size()==1&&s.events[0].id==base+1,"manual expired prefix");
         s.events.clear();s.update(100);check(s.events.size()==1&&s.events[0].id==base&&s.events[0].type==GameEvent::PlayerMiss,"expired note not missed");
         s.events.clear();
         for(uint64_t i=2;i<=n;++i){
             s.press(0,100);check(s.events.size()==1&&s.events[0].id==base+i&&s.events[0].stack==1,"manual distinct duplicate");
             s.events.clear();
         }
         s.update(100);check(s.events.empty()&&s.allResolved()&&s.misses==Count(1),"manual duplicates resolved");
         s.compactPaged(101);check(s.pagedResidentNotes()==0,"manual duplicates compacted");
         std::cout<<"dense repeated input: "<<n<<" individual presses passed\n";}
        // Sparse compaction must retain old overlapping holds and adjust
        // future/active indices, without reordering notes or events.
        {Chart meta;meta.preserveIndividualNotes=true;SessionConfig cfg;cfg.botplay=true;cfg.practice=true;
         Session a;a.initPaged(meta,cfg,Count(7),Count());
         Note n;n.side=1;n.time=0;n.length=1000;a.appendPaged(n,0);
         n.time=10;n.length=0;a.appendPaged(n,1);
         n.time=20;n.length=500;a.appendPaged(n,2);
         n.time=30;n.length=0;a.appendPaged(n,3);
         n.time=40;n.length=1500;a.appendPaged(n,4);
         n.time=1000;n.length=0;a.appendPaged(n,5);
         n.time=2000;n.length=0;a.appendPaged(n,6);
         a.finishPagedInput();a.update(40);a.events.clear();
         Session reference=a;
         a.compactPaged(100);
         check(a.pagedResidentNotes()==5&&a.maxSustain(1,0)==1500&&a.lane(1,0)[0].id==0&&a.lane(1,0)[1].id==2&&a.lane(1,0)[2].id==4,"sparse compaction order");
         for(double time:{520.,1000.,1540.,2000.,2100.}){
             a.update(time);reference.update(time);same(a,reference);
             for(size_t i=0;i<a.events.size();++i)check(a.events[i].id==reference.events[i].id,"sparse remap event ID");
             a.events.clear();reference.events.clear();a.compactPaged(time+0.5);
         }
         check(a.allResolved()&&a.pagedResidentNotes()==0&&a.maxSustain(1,0)==0,"sparse compaction final state");}
        // A single on-screen head can represent identical GHX records.
        // Every ID still gets its own hit, sustain and visibility state.
        {
            Chart meta;
            meta.preserveIndividualNotes = true;
            SessionConfig cfg;
            cfg.botplay = true;
            Session session;
            session.initPaged(meta, cfg, Count(2048), Count());
            Note note;
            note.side = 1;
            note.time = 100;
            note.length = 250;
            for (unsigned i = 0; i < 2048; ++i) session.appendPaged(note, i);
            session.finishPagedInput();
            GhxLaneBatch batch(true, true, false);
            const auto& lane = session.lane(1, 0);
            unsigned heads = 0, trails = 0;
            for (size_t i = lane.size(); i-- > 0;) {
                if (!batch.shareTrail(lane[i])) ++trails;
                if (!batch.sharesHead(lane[i])) {
                    batch.submitted(lane[i]);
                    ++heads;
                }
                session.markRendered(1, 0, i);
            }
            check(heads == 1 && trails == 1, "identical GHX draw calls");
            check(session.pendingUntil(1, 150).sat64() == lane.size(), "pending unit range");
            check(session.nextOverlapCandidate(1, 0, 0, 351) == lane.size(), "marking a head disabled endpoints");
            LaneNote other = lane.front();
            other.len += 1;
            check(!batch.shareTrail(other), "distinct tails collapsed");
            other.type++;
            check(!batch.sharesHead(other) && !batch.shareTrail(other), "distinct skin collapsed");
            for (GhxLaneBatch separate : {GhxLaneBatch(false,true,false), GhxLaneBatch(true,true,true),
                                          GhxLaneBatch(true,false,false)}) {
                separate.submitted(lane[0]);
                check(!separate.sharesHead(lane[1]) && !separate.shareTrail(lane[0]) &&
                      !separate.shareTrail(lane[1]), "unsafe hold batch");
            }
            session.update(100);
            check(session.takeSkipped().isZero() && session.events.size() == lane.size(), "shared heads marked skipped");
            for (size_t i = 0; i < lane.size(); ++i)
                check(session.events[i].id == i && session.events[i].stack == 1, "shared head identity");
            session.events.clear();
            session.update(350);
            check(session.events.size() == lane.size() && session.allResolved(), "shared sustain completion");
        }
        {
            Chart meta;
            meta.preserveIndividualNotes = true;
            Session session;
            session.initPaged(meta, SessionConfig{}, Count(), Count(3));
            Note note;
            note.side = 0;
            note.time = 100;
            session.appendPaged(note, 0);
            session.appendPaged(note, 1);
            note.time = 101;
            session.appendPaged(note, 2);
            session.finishPagedInput();
            const auto& lane = session.lane(0, 0);
            GhxLaneBatch batch(true, false, false);
            batch.submitted(lane[1]);
            session.markRendered(0, 0, 1);
            if (batch.sharesHead(lane[0])) session.markRendered(0, 0, 0);
            check(!batch.sharesHead(lane[2]), "nearby tap counted as identical");
            session.update(101);
            check(session.opponentHits.sat64() == 3 && session.takeSkipped().sat64() == 1,
                  "only the truly unseen opponent head should be skipped");
        }
        // A single long hold should not force scanning every intervening
        // short note in the visible-window queries.
        {Chart meta;meta.preserveIndividualNotes=true;SessionConfig cfg;cfg.botplay=true;cfg.practice=true;
         Session a;a.initPaged(meta,cfg,Count(4096),Count());
         Note n;n.side=1;n.time=0;n.length=10000;a.appendPaged(n,0);
         for(uint64_t i=1;i<4096;++i){n.time=double(i);n.length=0;a.appendPaged(n,i);}
         a.finishPagedInput();a.update(3000);a.events.clear();
         check(a.nextOverlapCandidate(1,0,256,3000)==2816,"endpoint group skipping");
         check(a.nextOverlapCandidate(1,0,256,255)==256,"endpoint inclusive");
         // The unindexed copy uses the same queries and full old scan.
         Session reference=a;(void)reference.laneMut(1,0);
         auto compare=[&]{
             std::vector<uint64_t> ids,other;
             auto r=ghxVisibleNotes(a,3000,3500,10000,[&](const GhxVisibleNote& v){ids.push_back(v.id);});
             auto q=ghxVisibleNotes(reference,3000,3500,10000,[&](const GhxVisibleNote& v){other.push_back(v.id);});
             check(r.visible==q.visible&&r.submitted==q.submitted&&ids==other&&ids.front()==0,"endpoint visible equivalence");
             auto x=ghxScriptWindow(a,3000,3500),y=ghxScriptWindow(reference,3000,3500);
             check(x.size()==y.size(),"endpoint script count");
             for(size_t i=0;i<x.size();++i)check(x[i].id==y[i].id&&x[i].index==y[i].index,"endpoint script order");
         };
         compare();a.compactPaged(2900);reference.compactPaged(2900);compare();
         check(a.nextOverlapCandidate(1,0,a.lane(1,0).size(),3000)==a.lane(1,0).size(),"endpoint terminal");
         check(reference.nextOverlapCandidate(1,0,1,100000)==1,"mutable lane conservative fallback");}
        // Streaming diagnostics must preserve event fields, order, state
        // and individual IDs, including holds and misses.
        {for(bool bot:{false,true}){
         SessionConfig cfg;cfg.botplay=bot;cfg.practice=true;
         GhxPagingConfig p;p.maxPageNotes=1;p.lookAheadMs=500;
         GhxPagedSession queued(path("indexed.ghx"),cfg,p),streamed(path("indexed.ghx"),cfg,p);
         for(double time=-1000;time<=1500;time+=5){
             queued.update(time);size_t i=0;
             streamed.updateStreaming(time,[&](const GameEvent& x){
                 check(i<queued.session().events.size(),"unexpected streamed event");
                 const auto& y=queued.session().events[i++];
                 check(x.type==y.type&&x.id==y.id&&x.lane==y.lane&&x.rating==y.rating&&x.time==y.time&&x.errMs==y.errMs&&x.length==y.length&&x.flags==y.flags&&x.noteType==y.noteType&&x.stack==1&&y.stack==1,"streamed event mismatch");
             });
             check(i==queued.session().events.size()&&streamed.session().events.empty(),"streamed event count or queue");
             queued.clearEvents();same(queued.session(),streamed.session());
         }
         check(queued.allResolved()&&streamed.allResolved(),"streamed resolution");
         streamed.saveCheckpoint();check(streamed.hasCheckpoint(),"streamed checkpoint");}
         SessionConfig cfg;cfg.botplay=true;GhxPagedSession failed(path("indexed.ghx"),cfg);
         bool refused=false;try{failed.updateStreaming(100,[](const GameEvent&){throw std::runtime_error("sink failed");});}catch(const std::runtime_error&){refused=true;}
         check(refused&&failed.failed()&&!failed.allResolved(),"stream visitor failure not fatal");}
        // Admission count is uint64, not a local page/vector index.
        check(ghxParseAdmissionLimit("4294967297")==4294967297ULL,"32-bit admission truncation");
        check(ghxParseAdmissionLimit("10000000000")==10000000000ULL,"10B admission truncation");
        check(ghxParseAdmissionLimit("18446744073709551615")==UINT64_MAX,"uint64 admission maximum");
        for(auto bad:{"","0","-1","+1","1x","18446744073709551616"}){
            bool rejected=false;try{(void)ghxParseAdmissionLimit(bad);}catch(const std::runtime_error&){rejected=true;}
            check(rejected,"invalid admission accepted");
        }
        {Chart c;ghxCheckGraphicalClock(c,781250000.0); // 10B generator's final timestamp
         ghxCheckGraphicalClock(c,3e12);
         check(clockIndex(4294967297.75)==4294967297LL&&clockIndex(-4294967297.25)==-4294967298LL,"64-bit clock floor");
         check(fmtTime(4294967297.0)=="71582788:17","64-bit duration label");
         check(fmtTime(1e30)=="--:--","duration overflow label");
         bool rejected=false;try{ghxCheckGraphicalClock(c,1e20);}catch(const std::runtime_error&){rejected=true;}
         check(rejected,"graphical step overflow accepted");
         ghxCheckScriptIdentityRange(c,UINT64_MAX);}
        // Exercise the real UINT32 ordinal boundary through overlapping
        // hold references, compaction, a copied session and completion.
        {Chart meta;meta.preserveIndividualNotes=true;SessionConfig cfg;cfg.botplay=true;cfg.practice=true;
         Session a;a.initPaged(meta,cfg,Count(4),Count());
         constexpr uint64_t base=uint64_t(UINT32_MAX)-1;
         Note n;n.side=1;n.time=0;n.length=0;a.appendPaged(n,base);
         n.time=10;n.length=500;a.appendPaged(n,base+1);
         n.time=20;n.length=1000;a.appendPaged(n,base+2);
         n.time=30;n.length=0;a.appendPaged(n,base+3);
         a.finishPagedInput();a.update(30);
         check(a.events.size()==4,"ordinal boundary hit count");
         for(size_t i=0;i<4;++i)check(a.events[i].id==base+i&&a.events[i].stack==1,"ordinal boundary hit");
         a.events.clear();Session reference=a;a.compactPaged(100);
         check(a.pagedResidentNotes()==2&&a.lane(1,0)[0].id==base+1&&a.lane(1,0)[1].id==base+2,"ordinal boundary remap");
         for(double time:{510.,1020.}){
             a.update(time);reference.update(time);same(a,reference);
             check(a.events.size()==1&&a.events[0].id==(time==510.?base+1:base+2),"ordinal boundary hold");
             a.events.clear();reference.events.clear();
         }
         a.compactPaged(1021);check(a.allResolved()&&a.pagedResidentNotes()==0,"ordinal boundary resolution");}
        // Synthetic physical identifiers above 32 bits: no huge fixture needed.
        {Chart meta;meta.preserveIndividualNotes=true;SessionConfig cfg;cfg.botplay=true;
         Session s;s.initPaged(meta,cfg,Count(2),Count());
         Note n;n.side=1;n.time=100;n.length=300;
         uint64_t id=(uint64_t(1)<<40)+17;
         s.appendPaged(n,id);n.time=200;n.length=0;s.appendPaged(n,id+1);s.finishPagedInput();
         auto refs=ghxScriptWindow(s,90,250);
         check(refs.size()==2&&refs[0].id==id&&refs[1].id==id+1,"window record IDs");
         bool refused=false;try{ghxScriptWindow(s,90,250,1);}catch(const std::runtime_error&){refused=true;}
         check(refused,"script window budget");
         auto view=ghxVisibleNotes(s,90,250,1,[&](const GhxVisibleNote& v){check(v.id==id,"view ID truncated");});
         check(view.visible==2&&view.submitted==1,"view budget changes visibility count");
         s.update(100);check(s.events.size()==1&&s.events[0].id==id,"64-bit hit ID truncated");
         s.events.clear();s.update(200);check(s.events.size()==1&&s.events[0].id==id+1,"64-bit second ID truncated");
         s.events.clear();s.compactPaged(250);check(s.pagedResidentNotes()==1,"64-bit sustain lost");
         refs=ghxScriptWindow(s,250,350);
         check(refs.size()==1&&refs[0].id==id,"script window lost active sustain");
         auto hold=ghxVisibleNotes(s,250,350,10,[&](const GhxVisibleNote& v){
             check(v.id==id&&v.sustain&&!v.head&&v.fromMs==250&&v.toMs==350,"clipped active sustain");
         });
         check(hold.visible==1&&hold.submitted==1,"active sustain not rendered");
         s.update(400);check(s.events.size()==1&&s.events[0].id==id,"64-bit hold ID truncated");
         check(s.allResolved()&&s.judged()==Count(2),"64-bit judgement mismatch");}
        std::cout<<"Incremental gameplay equivalence and 64-bit event IDs passed\n";return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
