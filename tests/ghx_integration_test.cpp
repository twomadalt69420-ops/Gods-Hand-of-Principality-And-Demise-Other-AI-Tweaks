#include "ghx_chart.hpp"
#include "session.hpp"
#include "song_scan.hpp"
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace gh;
static void check(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
int main(int argc,char** argv) {
    try {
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
        SongScan scan;scanSongsDir(root.string(),scan);
        bool found=false;
        for(const auto& song:scan.songs)for(const auto& chart:song.chartPaths)
            if(hasGhxExtension(chart))found=true;
        check(found,"GHX-only song not found by library scanner");
        std::cout<<"GHX library discovery passed\n";
        return 0;
    } catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
