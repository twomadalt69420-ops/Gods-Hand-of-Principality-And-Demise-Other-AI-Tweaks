#include "ghx/encoder.hpp"
#include <iostream>
#include <stdexcept>
#include <string>
#include <cstdint>
using namespace ghx;
void check(bool v,const char* m){if(!v)throw std::runtime_error(m);}
void le(std::string& s,uint32_t n){for(unsigned i=0;i<4;++i)s.push_back(char((n>>(8*i))&255));}
int main(){
    try{
        std::string raw;
        for(unsigned i=0;i<500;++i){
            auto note="["+std::to_string(i*125)+","+std::to_string(i%8)+",0,\"Normal\",{\"tag\":\"a,b\"}]";
            if(i<2)note="[0,3,0,\"same\"]";
            if(i==2)note="[-0.000,2,1E-20]";
            if(i==3)note="[1.234567890123456789,3,100000000000000000000000]";
            le(raw,i/250);le(raw,static_cast<uint32_t>(note.size()));raw+=note;
        }
        for(unsigned codec=0;codec<24;++codec){
            auto packed=encode_block_as(codec,raw);
            check(decode_block(codec,packed,raw.size())==raw,"forced codec exact roundtrip");
            bool rejected=false;
            try{(void)decode_block(codec,{},raw.size());}catch(const std::runtime_error&){rejected=true;}
            check(rejected,"empty compressed input accepted");
            std::cout<<"codec "<<codec<<" passed, "<<packed.size()<<" bytes\n";
        }
        auto old=encode_block(raw,CompressionProfile::v20_absolute);
        auto now=encode_block(raw,CompressionProfile::absolute);
        check(now.payload.size()<=old.payload.size(),"absolute regressed against codec 19 profile");
        check(decode_block(now.codec,now.payload,raw.size())==raw,"absolute roundtrip");
        std::cout<<"absolute codec "<<now.codec<<" bytes "<<now.payload.size()<<" vs previous "<<old.payload.size()<<"\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
