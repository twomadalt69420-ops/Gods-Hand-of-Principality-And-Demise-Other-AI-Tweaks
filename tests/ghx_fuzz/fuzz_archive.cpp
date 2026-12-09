#include "ghx/reader.hpp"
#include "ghx/temporal.hpp"
#include <openssl/sha.h>
#include <filesystem>
#include <fstream>
#include <random>
#include <stdexcept>
#include <cstdlib>
#include <cstdint>
#include <string>
namespace {
struct Temp {
    std::filesystem::path dir;
    Temp(){std::random_device rng;for(int i=0;i<32;++i){
        auto p=std::filesystem::temp_directory_path()/("ghx-fuzz-"+std::to_string(rng())+"-"+std::to_string(rng()));
        if(std::filesystem::create_directory(p)){dir=p;return;}
    }throw std::runtime_error("fuzz temp unavailable");}
    ~Temp(){std::error_code e;std::filesystem::remove_all(dir,e);}
};
uint64_t get(std::string_view d,size_t p,unsigned n){uint64_t v=0;for(unsigned i=0;i<n;++i)v|=uint64_t(static_cast<unsigned char>(d[p+i]))<<(8*i);return v;}
void reseal(std::string& d){
    if(d.size()<60)return;
    auto footer=d.size()-52;auto start=get(d,footer+4,8),length=get(d,footer+12,8);
    if(start<8||start>footer||!length||length!=footer-start)return;
    unsigned char hash[32];
    if(!SHA256(reinterpret_cast<const unsigned char*>(d.data()+start),static_cast<size_t>(length),hash))std::abort();
    d.replace(footer+20,32,reinterpret_cast<const char*>(hash),32);
}
}
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data,size_t n){
    if(n<2||n>131072)return 0;
    static Temp temp;
    auto path=temp.dir/"fuzz.ghx";
    std::string bytes(reinterpret_cast<const char*>(data+1),n-1);
    if(data[0]&1)reseal(bytes);
    {std::ofstream out(path,std::ios::binary|std::ios::trunc);out.write(bytes.data(),static_cast<std::streamsize>(bytes.size()));out.close();if(!out)std::abort();}
    try{
        ghx::Reader rd(path);
        if(rd.visit_all({},4096)!=rd.declared_notes())std::abort();
        if(rd.indexed()){
            ghx::StreamingOptions opts;opts.max_notes=4096;opts.index_bytes=1u<<20;opts.cache_bytes=1u<<20;
            ghx::TemporalReader temporal(path,opts);
            if(!temporal.fully_verified()||temporal.notes()!=rd.declared_notes())std::abort();
        }
    }catch(const std::runtime_error&){}
    return 0;
}
