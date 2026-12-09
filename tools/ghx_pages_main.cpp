// Diagnostic for the experimental fork; no gameplay or expanded chart.
#include "ghx_pages.hpp"
#include <charconv>
#include <chrono>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>
using namespace gh;
static uint64_t number(std::string_view text,bool allowZero=false) {
    uint64_t n=0;auto p=std::from_chars(text.data(),text.data()+text.size(),n);
    if(p.ec!=std::errc{} || p.ptr!=text.data()+text.size() || (!allowZero&&n==0))
        throw std::runtime_error("expected positive integer argument");
    return n;
}
int main(int argc,char** argv){
    try {
        if(argc==4&&std::string_view(argv[2])=="--section-page"){
            // Full admission, including unused sections, precedes output.
            GhxPageSource source(argv[1],ghxDesktopAdmission());
            std::cout<<source.sectionPageJson(number(argv[3],true))<<'\n';
            return 0;
        }
        if(argc==3&&std::string_view(argv[2])=="--sections"){
            GhxPageSource source(argv[1],ghxDesktopAdmission());
            std::cout<<"{\"revision\":"<<source.revision()<<",\"sections\":"<<source.sections()
                     <<",\"section_pages\":"<<source.sectionPages()<<",\"section_rows\":"<<source.sectionPageRows()
                     <<",\"verified_notes\":"<<source.notes()<<"}\n";
            return 0;
        }
        if(argc<4) {
            std::cerr<<"usage: ghx-pages FILE BEGIN_MS END_MS [--overlaps] [--page-records N] [--page-bytes N] [--max-notes N] [--index-mib N] [--cache-mib N]\n";
            std::cerr<<"       ghx-pages FILE --sections | --section-page INDEX\n";
            return 2;
        }
        GhxPageOptions options;size_t rows=65536,bytes=8u<<20;bool overlaps=false;
        for(int i=4;i<argc;++i) {
            std::string_view opt=argv[i];
            if(opt=="--overlaps"){overlaps=true;continue;}
            if(i+1==argc)throw std::runtime_error("missing option value");
            auto n=number(argv[++i]);
            if(opt=="--max-notes")options.maxNotes=n;
            else if((opt=="--index-mib"||opt=="--cache-mib")&&n<=SIZE_MAX/(1u<<20)){
                auto size=size_t(n)*(1u<<20);if(opt=="--index-mib")options.indexBytes=size;else options.cacheBytes=size;
            }
            else if(opt=="--page-records" && n<=65536)rows=static_cast<size_t>(n);
            else if(opt=="--page-bytes" && n<=(8u<<20))bytes=static_cast<size_t>(n);
            else throw std::runtime_error("unknown option or invalid limit");
        }
        auto t0=std::chrono::steady_clock::now();
        GhxPageSource source(argv[1],options);
        auto t1=std::chrono::steady_clock::now();
        source.reset(argv[2],argv[3],overlaps);source.prefetch();
        uint64_t matched=0,pages=0;size_t peakRows=0,peakBytes=0,peakCache=0;
        for(;;){
            auto page=source.next(rows,bytes);
            ++pages;matched+=page.records.size();
            if(page.records.size()>peakRows)peakRows=page.records.size();
            if(page.rawBytes>peakBytes)peakBytes=page.rawBytes;
            auto cache=source.stats().cachedBytes;if(cache>peakCache)peakCache=cache;
            if(page.done)break;
            if(page.records.empty())throw std::runtime_error("pagination stalled");
        }
        auto t2=std::chrono::steady_clock::now();
        auto stats=source.stats();
        std::cout<<"{\"verified_notes\":"<<source.notes()<<",\"blocks\":"<<source.blocks()
                 <<",\"matched\":"<<matched<<",\"pages\":"<<pages
                 <<",\"peak_page_records\":"<<peakRows<<",\"peak_page_raw_bytes\":"<<peakBytes
                 <<",\"peak_cache_charge_bytes\":"<<peakCache<<",\"cache_hits\":"<<stats.hits
                 <<",\"decoded_blocks\":"<<stats.decodedBlocks<<",\"evictions\":"<<stats.evictions
                 <<",\"index_seconds\":"<<std::chrono::duration<double>(t1-t0).count()
                 <<",\"query_seconds\":"<<std::chrono::duration<double>(t2-t1).count()<<"}\n";
        return 0;
    } catch(const std::exception& e){std::cerr<<"GHX pages: "<<e.what()<<'\n';return 1;}
}
