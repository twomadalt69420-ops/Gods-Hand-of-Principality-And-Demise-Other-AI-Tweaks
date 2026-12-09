#include "ghx_paged_session.hpp"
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
        if(argc<2){std::cerr<<"usage: ghx-paged-play FILE [--step-ms N] [--max-active N] [--max-notes N] [--page-records N] [--max-steps N]\n";return 2;}
        GhxPagingConfig p;uint64_t step=4,maxSteps=10000000;
        for(int i=2;i<argc;++i) {
            std::string_view opt=argv[i];if(i+1==argc)throw std::runtime_error("missing option value");
            auto n=number(argv[++i]);
            if(opt=="--step-ms"&&n<=1000)step=n;
            else if(opt=="--max-active"&&n<=UINT32_MAX)p.maxActiveNotes=size_t(n);
            else if(opt=="--max-notes")p.sourceOptions.maxNotes=n;
            else if(opt=="--page-records"&&n<=65536)p.maxPageNotes=size_t(n);
            else if(opt=="--max-steps")maxSteps=n;
            else throw std::runtime_error("unknown option or invalid limit");
        }
        SessionConfig cfg;cfg.botplay=true;
        auto t0=std::chrono::steady_clock::now();GhxPagedSession session(argv[1],cfg,p);
        auto t1=std::chrono::steady_clock::now();
        double end=session.metadata().lengthMs+1000;
        if(!std::isfinite(end)||end>double(maxSteps)*double(step)-1000)throw std::runtime_error("simulation step budget exceeded");
        uint64_t steps=0;
        for(double t=-1000;t<=end;t+=double(step)) {
            if(++steps>maxSteps)throw std::runtime_error("simulation step budget exceeded");
            session.update(t);session.clearEvents();
        }
        if(!session.allResolved()||session.loadedNotes()!=session.metadata().rawNoteCount.sat64())
            throw std::runtime_error("simulation incomplete");
        auto t2=std::chrono::steady_clock::now();auto& s=session.session();
        std::cout<<"{\"verified_notes\":"<<session.loadedNotes()<<",\"peak_active_notes\":"<<session.peakActiveNotes()
                 <<",\"page_record_limit\":"<<p.maxPageNotes<<",\"score\":\""<<s.score.str()<<"\",\"judged\":\""<<s.judged().str()
                 <<"\",\"misses\":\""<<s.misses.str()<<"\",\"opponent_hits\":\""<<s.opponentHits.str()
                 <<"\",\"index_seconds\":"<<std::chrono::duration<double>(t1-t0).count()
                 <<",\"simulation_seconds\":"<<std::chrono::duration<double>(t2-t1).count()<<"}\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<"GHX paged gameplay: "<<e.what()<<'\n';return 1;}
}
