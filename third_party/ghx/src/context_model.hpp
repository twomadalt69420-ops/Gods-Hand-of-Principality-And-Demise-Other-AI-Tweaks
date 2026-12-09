#pragma once
#include <array>
#include <vector>
#include <cstdint>
#include <algorithm>
namespace ghx::detail {
struct ContextModel {
    std::array<std::vector<unsigned char>,6> zeros,ones;
    std::array<unsigned,6> keys{};
    std::uint64_t history=0;
    unsigned length=0,active=0;
    ContextModel(){
        for(unsigned i=0;i<6;++i){zeros[i].resize(i?65536:256);ones[i].resize(i?65536:256);}
    }
    unsigned predict(unsigned prefix){
        active=length+1;keys[0]=prefix;
        if(length)keys[1]=unsigned((history&255)<<8)|prefix;
        for(unsigned i=2;i<=length;++i){
            auto x=history&((std::uint64_t(1)<<(8*i))-1);
            keys[i]=unsigned((x*0x9E3779B185EBCA87ULL+std::uint64_t(prefix)*0xC2B2AE3D27D4EB4FULL)>>48);
        }
        unsigned p=2048;
        for(unsigned i=0;i<active;++i){
            unsigned z=zeros[i][keys[i]],o=ones[i][keys[i]];
            p=(4*p+4096*z)/(4+z+o);
        }
        return std::clamp(p,1u,4095u);
    }
    void update(unsigned bit){
        for(unsigned i=0;i<active;++i){
            auto& z=zeros[i][keys[i]];auto& o=ones[i][keys[i]];
            if(unsigned(z)+o>=64){z=static_cast<unsigned char>((z+1)/2);o=static_cast<unsigned char>((o+1)/2);}
            z=static_cast<unsigned char>(z+1-bit);o=static_cast<unsigned char>(o+bit);
        }
    }
    void finish(unsigned byte){
        history=((history<<8)|byte)&0xffffffffffULL;length=std::min(5u,length+1);
    }
};
}
