#pragma once
#include <array>
namespace ghx::detail {
using Preset=std::array<unsigned,256>;
inline const std::array<Preset,8>& preset_models(){
    static const auto bank=[](){
        std::array<Preset,8> result{};
        for(auto& row:result)row.fill(1);
        for(unsigned b=0;b<256;++b){
            result[0][b]+=15;
            if(b<2)result[1][b]+=1920;
            if(b<4)result[2][b]+=960;
            if(b<16)result[3][b]+=240;
            if(b<64)result[4][b]+=60;
            if(b<16 || (b>=128 && b<144))result[5][b]+=120;
            if(b==0)result[6][b]+=3072;
            if(b<16)result[6][b]+=48;
            if(b>=32 && b<128)result[7][b]+=40;
        }
        return result;
    }();
    return bank;
}
}
