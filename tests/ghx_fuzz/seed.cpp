#include "ghx/encoder.hpp"
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
namespace fs=std::filesystem;
void le(std::string& s,uint64_t n,unsigned width){for(unsigned j=0;j<width;++j)s.push_back(char(n>>(8*j)));}
void put(const fs::path& p,const std::string& s){std::ofstream out(p,std::ios::binary);out.write(s.data(),static_cast<std::streamsize>(s.size()));out.close();if(!out)throw std::runtime_error("seed write failed");}
int main(int argc,char** argv){
    if(argc!=2)return 2;
    fs::path root=argv[1];fs::create_directories(root/"codec");fs::create_directories(root/"bank");
    std::string raw;
    for(unsigned i=0;i<128;++i){auto n="["+std::to_string(i*i)+","+std::to_string(i%8)+",0]";le(raw,0,4);le(raw,n.size(),4);raw+=n;}
    for(unsigned codec=0;codec<=30;++codec){
        if(codec>=27&&codec!=30)continue;
        auto packed=ghx::encode_block_as(codec,raw);
        if(ghx::decode_block(codec,packed,raw.size())!=raw)throw std::runtime_error("seed roundtrip failed");
        std::string s(1,char(codec));le(s,raw.size(),4);s+=packed;put(root/"codec"/std::to_string(codec),s);
    }
    ghx::ModelBank bank{};for(auto& row:bank)row.fill(16);
    auto packed=ghx::encode_trained(raw,bank);
    if(packed.empty()||ghx::decode_trained(packed,raw.size(),bank)!=raw)throw std::runtime_error("trained seed failed");
    std::string s(1,char(27));le(s,raw.size(),4);s+=packed;put(root/"codec"/"27",s);
    s.clear();le(s,raw.size(),4);for(auto& row:bank)for(auto f:row)le(s,f,2);s+=packed;put(root/"bank"/"valid",s);
    s[4]=0;put(root/"bank"/"invalid",s);
}
