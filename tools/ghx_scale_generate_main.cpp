// Explicit synthetic archive scale test. No record multiplier or generator
// instruction is stored in GHX; every Writer::append is one record.
#include "ghx/writer.hpp"
#include "ghx/temporal.hpp"
#include "sha256.hpp"
#include <array>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
namespace fs=std::filesystem;
using U=uint64_t;
static void check(bool b,const char* why){if(!b)throw std::runtime_error(why);}
static constexpr U sectionSize=65536,group=128,maxScale=10000000000ULL;
static_assert((maxScale+sectionSize-1)/sectionSize<=UINT32_MAX);
static_assert(group%8==0);
static U count(const char* arg){
    std::string_view s(arg);U n=0;
    auto r=std::from_chars(s.data(),s.data()+s.size(),n);
    check(r.ec==std::errc{}&&r.ptr==s.data()+s.size()&&n&&n<=maxScale,"expected 1..10000000000 records");
    return n;
}
struct Temp {
    fs::path dir;
    explicit Temp(const fs::path& parent){
        std::random_device random;
        for(int i=0;i<32;++i){
            auto p=parent/(".ghx-scale-"+std::to_string(random())+"-"+std::to_string(random()));
            if(fs::create_directory(p)){dir=std::move(p);return;}
        }
        throw std::runtime_error("cannot create temporary scale directory");
    }
    ~Temp(){std::error_code ec;fs::remove_all(dir,ec);}
};
static void hashRecord(gh::Sha256& h,uint32_t section,std::string_view note){
    uint8_t bytes[8];auto n=uint32_t(note.size());
    for(unsigned i=0;i<4;++i){bytes[i]=uint8_t(section>>(8*i));bytes[i+4]=uint8_t(n>>(8*i));}
    h.update(bytes,8);h.update(note.data(),note.size());
}
int main(int argc,char** argv){
    try{
        check(argc>=3,"usage: ghx-scale-generate NEW.ghx NOTE_COUNT [--grouped] [--profile fast|balanced|absolute] [--block-size BYTES] [--no-block-cache] [--no-decode-cache] [--construct-only | --verify-existing]");
        fs::path destination(argv[1]);auto n=count(argv[2]);
        bool grouped=false,reuseDecoded=true,constructOnly=false,verifyExisting=false;
        ghx::WriterOptions options;options.max_notes=n;options.indexed=true;options.page_rows=32;
        options.profile=ghx::CompressionProfile::fast;options.workers=2;
        for(int i=3;i<argc;++i){
            std::string_view flag(argv[i]);
            if(flag=="--grouped"){grouped=true;continue;}
            if(flag=="--construct-only"){constructOnly=true;continue;}
            if(flag=="--verify-existing"){verifyExisting=true;continue;}
            if(flag=="--no-block-cache"){options.reuse_identical_blocks=false;continue;}
            if(flag=="--no-decode-cache"){reuseDecoded=false;continue;}
            check(++i<argc,"missing scale option value");
            std::string_view value(argv[i]);
            if(flag=="--profile"){
                if(value=="fast")options.profile=ghx::CompressionProfile::fast;
                else if(value=="balanced")options.profile=ghx::CompressionProfile::balanced;
                else if(value=="absolute")options.profile=ghx::CompressionProfile::absolute;
                else throw std::runtime_error("invalid scale profile");
            }else if(flag=="--block-size"){
                auto bytes=count(argv[i]);check(bytes<=ghx::max_block,"invalid scale block size");options.block_size=size_t(bytes);
            }else throw std::runtime_error("unknown scale option");
        }
        if(grouped){options.compact_blocks=true;options.directory_groups=64;options.section_rows=128;}
        check(!constructOnly||!verifyExisting,"scale modes are mutually exclusive");
        if(verifyExisting)check(fs::is_regular_file(fs::symlink_status(destination)),"expected existing scale archive");
        else check(!fs::exists(fs::symlink_status(destination)),"destination already exists");
        auto parent=destination.parent_path();if(parent.empty())parent=".";
        Temp temp(parent);auto candidate=verifyExisting?destination:temp.dir/"chart.ghx";
        auto started=std::chrono::steady_clock::now();
        std::string skeleton="{\"song\":{\"song\":\"GHX native scale\",\"bpm\":120,\"keyCount\":4,\"notes\":[";
        const U sectionCount=(n-1)/sectionSize+1;
        const std::string sectionSkeleton="{\"mustHitSection\":false,\"sectionNotes\":[]}";
        if(!grouped)for(U i=0;i<sectionCount;++i){
            if(i)skeleton+=',';
            skeleton+=sectionSkeleton;
        }
        skeleton+="]}}";
        gh::Sha256 expected;
        ghx::WindowCacheStats windowStats;
        if(!verifyExisting){
            std::ofstream out(candidate,std::ios::binary);check(bool(out),"cannot open temporary archive");
            ghx::Writer writer(out,options);
            std::array<std::string,8> noteTokens;
            for(U i=0;i<n;++i){
                if(i%1000000==0){
                    check(fs::space(parent).available>512ULL*1024*1024,"scale archive disk reserve exhausted");
                    if(i&&i%100000000==0)std::cerr<<"generated "<<i<<" explicit records\n";
                }
                // Cache only the eight JSON spellings for this timestamp.
                // Still append/hash every physical record separately.
                if(i%group==0){
                    const auto time=std::to_string((i/group)*10);
                    for(size_t lane=0;lane<noteTokens.size();++lane)
                        noteTokens[lane]="["+time+","+std::to_string(lane)+",0]";
                }
                auto section=uint32_t(i/sectionSize);
                if(grouped&&i%sectionSize==0)writer.append_section(section,sectionSkeleton);
                const auto& note=noteTokens[size_t(i%8)];
                writer.append(section,note);hashRecord(expected,section,note);
            }
            check(writer.finish(skeleton)==n,"writer count mismatch");
            windowStats=writer.window_cache_stats();
            out.close();check(bool(out),"archive close failed");
        }
        auto written=std::chrono::steady_clock::now();
        if(constructOnly){
            // Deliberately not an admitted archive. Only the independent
            // verify-existing job may report the verified note count.
            ghx::Reader layout(candidate);
            check(layout.revision()==(grouped?8u:3u)&&layout.base_revision()==(grouped?6u:3u)&&
                  layout.declared_notes()==n&&layout.sections()==sectionCount&&
                  layout.directory_group_width()==options.directory_groups&&layout.section_page_rows()==options.section_rows,
                  "constructed scale layout mismatch");
            auto bytes=fs::file_size(candidate);
            fs::create_hard_link(candidate,destination);
            std::cout<<"{\"generated_notes\":"<<n<<",\"verified_notes\":0,\"valid\":false,\"blocks\":"<<layout.blocks()
                     <<",\"archive_bytes\":"<<bytes<<",\"revision\":"<<layout.revision()<<",\"base_revision\":"<<layout.base_revision()
                     <<",\"directory_groups\":"<<options.directory_groups<<",\"sections\":"<<sectionCount
                     <<",\"block_size\":"<<options.block_size<<",\"expected_ordered_sha256\":\""<<expected.finishHex()
                     <<"\",\"write_seconds\":"<<std::chrono::duration<double>(written-started).count()<<"}\n";
            return 0;
        }
        gh::Sha256 actual;U seen=0;
        std::array<std::string,8> verifyTokens;
        ghx::StreamingOptions opts;opts.max_notes=n;opts.reuse_decoded_blocks=reuseDecoded;
        U seenSections=0,seenPages=0;
        ghx::SectionPageVisitor verifySections;
        if(grouped)verifySections=[&](U page,std::string_view data){
            check(page==seenPages++&&seenSections<sectionCount,"section page order mismatch");
            const auto rows=std::min<U>(options.section_rows,sectionCount-seenSections);
            std::string expectedPage="[";
            for(U i=0;i<rows;++i){if(i)expectedPage+=',';expectedPage+=sectionSkeleton;}
            expectedPage+=']';
            check(data==expectedPage,"scale section bytes mismatch");
            seenSections+=rows;
        };
        ghx::TemporalReader reader(candidate,opts,[&](const ghx::NoteRecord& r){
            check(seen<n&&r.section==seen/sectionSize,"scale record order/section mismatch");
            if(verifyExisting){
                // Independent explicit-record oracle; never trust a report
                // supplied by the construction job for the note contents.
                if(seen%group==0){
                    const auto time=std::to_string((seen/group)*10);
                    for(size_t lane=0;lane<verifyTokens.size();++lane)
                        verifyTokens[lane]="["+time+","+std::to_string(lane)+",0]";
                }
                check(r.json==verifyTokens[size_t(seen%8)],"scale record differs from independent oracle");
            }
            hashRecord(actual,r.section,r.json);++seen;
        },{}, {},verifySections);
        check(reader.sections()==sectionCount&&(!grouped||seenSections==sectionCount),"scale section count mismatch");
        {
            ghx::Reader layout(candidate);
            check(layout.revision()==(grouped?8u:3u)&&layout.base_revision()==(grouped?6u:3u)&&
                  layout.directory_group_width()==options.directory_groups&&layout.section_page_rows()==options.section_rows,
                  "scale archive layout mismatch");
        }
        auto digest=actual.finishHex();
        check(reader.fully_verified()&&reader.notes()==n&&seen==n&&(verifyExisting||digest==expected.finishHex()),"scale record digest mismatch");
        check(reader.manifest_json().starts_with("{\"chart\":"+skeleton+",\"notes\":"),"scale metadata mismatch");
        auto verified=std::chrono::steady_clock::now();
        auto bytes=fs::file_size(candidate);auto blocks=reader.blocks();
        if(!verifyExisting)fs::create_hard_link(candidate,destination);
        std::cout<<"{\"verified_notes\":"<<n<<",\"blocks\":"<<blocks<<",\"archive_bytes\":"<<bytes
                 <<",\"revision\":"<<reader.revision()<<",\"base_revision\":"<<(grouped?6:3)
                 <<",\"directory_groups\":"<<options.directory_groups<<",\"sections\":"<<sectionCount
                 <<",\"section_pages_verified\":"<<seenPages<<",\"block_size\":"<<options.block_size
                 <<",\"window_cache_hits\":"<<windowStats.hits<<",\"window_cache_misses\":"<<windowStats.misses
                 <<",\"decode_cache_hits\":"<<reader.decoded_window_stats().hits<<",\"decode_cache_misses\":"<<reader.decoded_window_stats().misses
                 <<",\"ordered_sha256\":\""<<digest<<"\",\"write_seconds\":"<<(verifyExisting?0.0:std::chrono::duration<double>(written-started).count())
                 <<",\"verify_seconds\":"<<std::chrono::duration<double>(verified-written).count()<<"}\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<"GHX scale: "<<e.what()<<'\n';return 1;}
}
