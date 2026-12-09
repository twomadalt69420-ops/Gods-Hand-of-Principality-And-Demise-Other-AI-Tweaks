#pragma once
#include <array>
#include <cstdint>
#include <string_view>
#include <stdexcept>
#include <algorithm>
namespace ghx::detail {
using PU=std::uint64_t;
using PI=std::int64_t;
constexpr PU coefficient_limit=1000000000000000000ULL;
struct Magnitude { bool neg=false;PU mag=0; };
inline Magnitude magnitude(PI n){return {n<0,n<0?PU(-(n+1))+1:PU(n)};}
inline Magnitude negate(Magnitude n){if(n.mag)n.neg=!n.neg;return n;}
inline Magnitude combine(Magnitude a,Magnitude b){
    if(a.neg==b.neg){
        if(b.mag>~PU(0)-a.mag)throw std::runtime_error("predictor magnitude overflow");
        return {a.neg,a.mag+b.mag};
    }
    return a.mag>=b.mag?Magnitude{a.neg,a.mag-b.mag}:Magnitude{b.neg,b.mag-a.mag};
}
struct History {
    std::array<PI,4> values{};unsigned count=0;
    void push(PI n){for(unsigned j=3;j>0;--j)values[j]=values[j-1];values[0]=n;count=std::min(4u,count+1);}
    Magnitude predict(unsigned order)const{
        constexpr int coeff[5][4]={{0,0,0,0},{1,0,0,0},{2,-1,0,0},{3,-3,1,0},{4,-6,4,-1}};
        unsigned k=std::min(order,count);PU positive=0,negative=0;
        for(unsigned j=0;j<k;++j){
            int c=coeff[k][j];auto m=magnitude(values[j]);
            auto term=m.mag*PU(c<0?-c:c);
            if(m.neg!=(c<0))negative+=term;else positive+=term;
        }
        // Each sum is bounded by 15*10^18 < UINT64_MAX.
        return positive>=negative?Magnitude{false,positive-negative}:Magnitude{true,negative-positive};
    }
};
inline bool residual(PI n,Magnitude pred,PU& out){
    auto r=combine(magnitude(n),negate(pred));
    if(r.mag>(r.neg?(PU(1)<<63):((PU(1)<<63)-1)))return false;
    out=r.neg && r.mag?2*(r.mag-1)+1:2*r.mag;return true;
}
inline PI reconstruct(Magnitude pred,PU zig){
    Magnitude r{bool(zig&1),(zig>>1)+(zig&1)};
    auto value=combine(pred,r);
    if(value.mag>coefficient_limit)throw std::runtime_error("predictor coefficient out of range");
    return value.neg?-PI(value.mag):PI(value.mag);
}
inline unsigned context(std::string_view lane,unsigned scale,bool conditioned){
    unsigned h=0;if(conditioned)for(unsigned char b:lane)h=(31*h+b)&15u;
    return h*13+scale;
}
}
