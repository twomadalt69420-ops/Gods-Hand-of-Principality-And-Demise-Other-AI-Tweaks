#include "ghx_pages.hpp"
#include <iostream>
#include <stdexcept>
#include <set>
#include <filesystem>
#include <utility>
using namespace gh;
static void check(bool b,const char* why){if(!b)throw std::runtime_error(why);}
int main(int argc,char** argv){
    try{
        check(argc==2,"expected paged fixture path");
        auto dir=std::filesystem::path(argv[1]).parent_path();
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
        for(const auto* name:{"corrupt.ghx","wrong-index.ghx","rev8-corrupt-group.ghx","rev8-many-corrupt.ghx"}) {
            bool refused=false;
            try{GhxPageSource bad((dir/name).string(),opts);}catch(const std::runtime_error&){refused=true;}
            check(refused,"corrupt archive/index admitted");
        }
        {
            GhxPageOptions small;small.cacheBytes=8192;
            GhxPageSource dense((dir/"dense.ghx").string(),small);
            check(dense.notes()==10003,"dense total");
            dense.reset("1000","1001");
            uint64_t count=0;std::pair<size_t,uint64_t> previous{};bool first=true;
            for(;;){
                auto page=dense.next(73,2048);
                check(page.records.size()<=73 && page.rawBytes<=2048,"dense page budget");
                for(const auto& record:page.records){
                    auto id=std::make_pair(record.block,record.row);
                    check(first || previous<id,"dense physical order");
                    first=false;previous=id;++count;
                    check(record.json=="[1000,0,0]","unexpected dense note");
                }
                check(dense.stats().cachedBytes<=small.cacheBytes,"dense cache budget");
                if(page.done)break;
                check(!page.records.empty(),"empty nonterminal page");
            }
            check(count==10000,"dense duplicates omitted or repeated");
            check(dense.stats().evictions>0,"LRU eviction was not exercised");
            dense.reset("1000","1001",true);
            count=0;for(;;){auto page=dense.next(71);count+=page.records.size();if(page.done)break;}
            check(count==10002,"unsorted cross-block sustain overlap");
            dense.reset("1100","1101",true);
            auto page=dense.next();
            check(page.done && page.records.size()==1,"exclusive end across blocks");
            bool refused=false;try{dense.reset("2","1");}catch(const std::runtime_error&){refused=true;}
            check(refused && dense.next().done,"invalid seek changed cursor");
        }
        {
            GhxPageSource empty((dir/"empty.ghx").string(),opts);
            empty.reset("0","1");
            check(empty.notes()==0 && empty.next().done,"empty archive");
        }
        // All four base layouts and all allowed grouping widths.
        for(unsigned base:{4u,5u,6u,7u})for(unsigned width:{16u,64u,256u}){
            auto name="rev8-base"+std::to_string(base)+"-g"+std::to_string(width)+".ghx";
            GhxPageSource grouped((dir/name).string(),opts);
            check(grouped.revision()==8&&grouped.notes()==5,"grouped header/count");
            grouped.reset("100","101");auto a=grouped.next(1),b=grouped.next(1);
            check(a.records.size()==1&&b.records.size()==1&&(a.records[0].block!=b.records[0].block||a.records[0].row!=b.records[0].row)&&a.records[0].json==b.records[0].json,
                  "grouped duplicate physical identity");
        }
        {GhxPageSource grouped((dir/"rev8-many.ghx").string(),opts);
         grouped.reset("15","66");uint64_t count=0;
         for(;;){auto page=grouped.next(3);count+=page.records.size();if(page.done)break;}
         check(count==51,"multi-group range query");}
        // Interleave lazy section metadata reads with a suspended note
        // query. Neither metadata cache eviction nor a rejected section
        // lookup may advance the note continuation.
        for(auto name:{"rev6.ghx","rev7.ghx"}){
            GhxPageSource paged((dir/name).string(),opts);
            check(paged.revision()>=6&&paged.sections()==3&&paged.sectionPages()==3&&paged.sectionPageRows()==1,"section source shape");
            paged.reset("-1","1");auto a=paged.next(1);auto cursor=paged.cursor();
            check(paged.sectionPageJson(2)=="[{\"sectionNotes\":[],\"mustHitSection\":true}]","unused section bytes");
            check(paged.sectionPageJson(1)=="[{\"sectionNotes\":[],\"mustHitSection\":false}]","section cache switch");
            bool refused=false;try{paged.sectionPageJson(3);}catch(const std::runtime_error&){refused=true;}
            check(refused,"invalid section page");
            auto after=paged.cursor();
            check(after.block==cursor.block&&after.row==cursor.row&&after.byteOffset==cursor.byteOffset&&after.done==cursor.done,"metadata changed note cursor");
            auto b=paged.next(1);
            check(a.records.size()==1&&b.records.size()==1&&a.records[0].row!=b.records[0].row&&a.records[0].json==b.records[0].json,"section interleaving changed records");
            uint64_t count=2;while(!paged.cursor().done)count+=paged.next(17).records.size();
            check(count==384,"section interleaved full query");
        }
        std::cout<<"GHX page cursor, duplicate IDs, overlap, budgets, corrupt index, dense paging and cache verified\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
