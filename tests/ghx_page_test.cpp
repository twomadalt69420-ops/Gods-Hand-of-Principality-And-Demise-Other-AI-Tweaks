#include "ghx_pages.hpp"
#include <iostream>
#include <stdexcept>
#include <set>
#include <utility>
using namespace gh;
static void check(bool b,const char* why){if(!b)throw std::runtime_error(why);}
int main(int argc,char** argv){
    try{
        check(argc==2,"expected paged fixture path");
        GhxPageOptions opts;opts.cacheBytes=1u<<20;
        GhxPageSource source(argv[1],opts);
        check(source.notes()==5,"incorrect verified total");
        source.reset("100","101");source.prefetch();
        auto a=source.next(1),b=source.next(1);
        check(a.records.size()==1 && b.records.size()==1 && b.done,"duplicate pagination failed");
        check(a.records[0].json==b.records[0].json &&
              a.records[0].row!=b.records[0].row,"duplicate identity lost");
        check(source.next().done && source.next().records.empty(),"end not stable");
        source.reset("210","225",true);
        check(source.next().records.size()==1,"overlap query lost active sustain");
        source.reset("225","226",true);
        check(source.next().records.empty(),"exclusive sustain endpoint");
        source.reset("100","101");
        bool rejected=false;try{source.next(1,1);}catch(const std::runtime_error&){rejected=true;}
        check(rejected && source.next(1).records[0].row==a.records[0].row,"failed query advanced cursor");
        source.reset("0","1000");
        std::set<std::pair<size_t,uint64_t>> identities;
        bool done=false;
        while(!done){
            auto page=source.next(2,128);done=page.done;
            check(page.rawBytes<=128,"byte budget");
            for(const auto& record:page.records)
                check(identities.emplace(record.block,record.row).second,"repeated physical record");
        }
        check(identities.size()==5,"incomplete scan");
        check(source.stats().cachedBytes<=opts.cacheBytes,"cache budget");
        source.clearCache();check(source.stats().cachedBytes==0,"cache clear");
        std::cout<<"GHX page cursor, duplicate IDs, overlap, budgets and cache verified\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
