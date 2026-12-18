#include "ghx_chart.hpp"
#include "ghx_gameplay_note.hpp"
#include "count_charts.hpp"
#include "session.hpp"
#include "song_scan.hpp"
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace gh;
static void check(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
static void checkGameplayNotes() {
    using namespace gh::ghx_detail;
    GameplayNote note;
    check(integerTriplet("[999999999999999,2047,42]", note) &&
          note.time == 999999999999999.0 && note.lane == 2047 && note.length == 42,
          "large integer triplet changed");
    for (const char* value : {"[1000000000000000,0,0]", "[01,0,0]", "[1,2.0,0]",
                              "[1,2,]", "[1,2,0]x]", "[1,2,0,true]", "[1,2048,0]"})
        check(!integerTriplet(value,note), "unexpected compact gameplay path");
    json::Document scratch;
    const auto typed = parseRecord(R"([1.25,7,3e-1,"Hurt Note"])", scratch);
    const auto alt = parseRecord("[12,2,0,true]", scratch);
    const auto plain = parseRecord("[12,2,0]", scratch);
    const auto escaped = parseRecord(R"([12,2,0,"A\u0042"])", scratch);
    check(typed.type == "Hurt Note" && typed.time == 1.25 && typed.length == 0.3 &&
          alt.alt && alt.type.empty() && !plain.alt && plain.type.empty() && escaped.type == "AB",
          "typed notes or scratch lifetime changed");
    for (const char* value : {"[1,2048,0]", "[1,-1,0]", "[1,1,-1]", "[1,1,1e-60]",
                              "[1,1,1e50]", "[1,1,0,{}]", "[1,1,0,true,null]"}) {
        bool refused=false;
        try { (void)parseRecord(value, scratch); }
        catch (const std::runtime_error&) { refused=true; }
        check(refused, "invalid gameplay record admitted");
    }
}
int main(int argc,char** argv) {
    try {
        checkGameplayNotes();
        check(argc==5,"expected valid plain, indexed compact, corrupt and unsupported fixtures");
        for(int i=1;i<=2;++i) {
            Chart c;std::string err;
            check(isGhxChart(argv[i]),"GHX not detected");
            auto peek=peekChart(argv[i]);
            check(peek.isChart && peek.song=="GHX fixture","GHX metadata peek failed");
            if(!loadChartFile(argv[i],"Hard",c,err))throw std::runtime_error(err);
            check(c.preserveIndividualNotes && !c.compressedSpam,"strict flag missing");
            check(c.notes.size()==5 && c.rawNoteCount==Count(5),"record count mismatch");
            check(c.playerNotes+c.opponentNotes==Count(5),"side count mismatch");
            unsigned duplicates=0,holds=0;
            for(const auto& n:c.notes) {
                check(n.count32()==1 && !(n.flags&kFlagBigCount),"merged or multiplied note");
                if(n.time==100 && n.lane==0)++duplicates;
                if(n.length==25)++holds;
            }
            check(duplicates==2 && holds==1,"duplicate or short sustain lost");
            c.finalize(120);
            check(c.notes.size()==5,"second finalize merged notes");
            Session session;SessionConfig config;config.botplay=true;
            session.init(c,config);
            for(double t=-1000;t<=c.lengthMs+1000;t+=4) {session.update(t);session.events.clear();}
            check(session.misses==0 && session.allResolved(),"botplay did not resolve individual records");
            std::cout<<"GHX "<<i<<" loaded 5 unit records, duplicate and sustain checks passed\n";
        }
        for(int i=3;i<=4;++i) {
            Chart c;c.title="unchanged";std::string err;
            check(!loadChartFile(argv[i],"Hard",c,err),"invalid GHX accepted");
            check(c.title=="unchanged","failed load mutated chart");
        }
        auto root=std::filesystem::path(argv[1]).parent_path()/"songs";
#ifdef GH_GHX_PORTABLE_READER
        check(!isGhxChart((root/"ghx-sections"/"ghx-sections.ghx").string()),
              "portable scanner advertised a chart that requires paging");
        const auto dest=root.parent_path()/"unsupported-write.ghx";
        check(!std::filesystem::exists(dest),"test destination already exists");
        std::string error;
        check(!writeExplicitJsonGhx(argv[1],dest.string(),error)&&!std::filesystem::exists(dest)&&
              error.find("disabled")!=std::string::npos,"portable reader unexpectedly enabled writing");
#endif
        SongScan scan;scanSongsDir(root.string(),scan);
        bool found=false;
        for(const auto& song:scan.songs)for(const auto& chart:song.chartPaths)
            if(hasGhxExtension(chart))found=true;
        check(found,"GHX-only song not found by library scanner");
        const auto loose=root.parent_path()/"loose-autochart";
        SongScan saved;scanSongsDir(loose.string(),saved);
        check(saved.songs.size()==1,"loose audio song missing");
        const auto& entry=saved.songs.front();
        check(entry.diffs.size()==4 && entry.chartPaths.size()==4 && entry.diffs.back()=="AutoChart Hard",
              "unmarked or paged AutoChart advertised, or saved GHX missing");
        const auto& input=entry.chartPaths.back();
        Chart marked;std::string why;
        check(loadChartFile(input,"AutoChart Hard",marked,why) && marked.autoCharted &&
              marked.preserveIndividualNotes && marked.notes.size()==5,"saved AutoChart flag or notes lost");
        for(const auto* name:{"converted.ghc","converted.ghx"}){
            const auto target=loose/name;
            why.clear();
            check(!convertChart(input,target.string(),why) && why.find("AutoChart")!=std::string::npos &&
                  !std::filesystem::exists(target),"conversion lost AutoChart provenance");
        }
        std::cout<<"GHX library discovery and AutoChart provenance passed\n";
        return 0;
    } catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
