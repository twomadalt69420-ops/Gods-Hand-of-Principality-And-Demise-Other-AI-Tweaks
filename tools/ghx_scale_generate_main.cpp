// Explicit synthetic archive scale test. No record multiplier or generator
// instruction is stored in GHX; every Writer::append is one record.
#include "ghx/writer.hpp"
#include "ghx/temporal.hpp"
#include "sha256.hpp"
#include <array>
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
        check(argc==3,"usage: ghx-scale-generate NEW.ghx NOTE_COUNT");
        fs::path destination(argv[1]);auto n=count(argv[2]);
        check(!fs::exists(fs::symlink_status(destination)),"destination already exists");
        auto parent=destination.parent_path();if(parent.empty())parent=".";
        Temp temp(parent);auto candidate=temp.dir/"chart.ghx";
        auto started=std::chrono::steady_clock::now();
        std::string skeleton="{\"song\":{\"song\":\"GHX native scale\",\"bpm\":120,\"keyCount\":4,\"notes\":[";
        for(U i=0;i<(n+sectionSize-1)/sectionSize;++i){
            if(i)skeleton+=',';
            skeleton+="{\"mustHitSection\":false,\"sectionNotes\":[]}";
        }
        skeleton+="]}}";
        gh::Sha256 expected;
        {
            std::ofstream out(candidate,std::ios::binary);check(bool(out),"cannot open temporary archive");
            ghx::WriterOptions options;options.max_notes=n;options.indexed=true;options.page_rows=32;
            options.profile=ghx::CompressionProfile::fast;options.workers=2;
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
                const auto& note=noteTokens[size_t(i%8)];
                writer.append(section,note);hashRecord(expected,section,note);
            }
            check(writer.finish(skeleton)==n,"writer count mismatch");
            out.close();check(bool(out),"archive close failed");
        }
        auto written=std::chrono::steady_clock::now();
        gh::Sha256 actual;U seen=0;
        ghx::StreamingOptions opts;opts.max_notes=n;
        ghx::TemporalReader reader(candidate,opts,[&](const ghx::NoteRecord& r){
            check(seen<n&&r.section==seen/sectionSize,"scale record order/section mismatch");
            hashRecord(actual,r.section,r.json);++seen;
        });
        auto digest=actual.finishHex();
        check(reader.fully_verified()&&reader.notes()==n&&seen==n&&digest==expected.finishHex(),"scale record digest mismatch");
        check(reader.manifest_json().starts_with("{\"chart\":"+skeleton+",\"notes\":"),"scale metadata mismatch");
        auto verified=std::chrono::steady_clock::now();
        auto bytes=fs::file_size(candidate);auto blocks=reader.blocks();
        fs::create_hard_link(candidate,destination);
        std::cout<<"{\"verified_notes\":"<<n<<",\"blocks\":"<<blocks<<",\"archive_bytes\":"<<bytes
                 <<",\"ordered_sha256\":\""<<digest<<"\",\"write_seconds\":"<<std::chrono::duration<double>(written-started).count()
                 <<",\"verify_seconds\":"<<std::chrono::duration<double>(verified-written).count()<<"}\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<"GHX scale: "<<e.what()<<'\n';return 1;}
}
