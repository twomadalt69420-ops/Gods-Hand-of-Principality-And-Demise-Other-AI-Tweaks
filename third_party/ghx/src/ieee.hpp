#pragma once
// Exact finite binary64 rendering. No floating-point formatting or rounding.
#include <cstdint>
#include <string>
#include <vector>
#include <stdexcept>

namespace ghx::ieee {
inline std::string render(std::uint64_t word,unsigned style) {
    auto exponent=unsigned((word>>52)&2047);
    if(exponent==2047 || style>1)throw std::runtime_error("invalid IEEE word/style");
    std::string sign=word>>63?"-":"";
    std::uint64_t coefficient=word&((std::uint64_t(1)<<52)-1);
    if(exponent)coefficient|=std::uint64_t(1)<<52;
    if(!coefficient)return sign+"0";
    int power=int(exponent?exponent:1)-1075;
    while(power<0 && !(coefficient&1)){coefficient>>=1;++power;}
    // Base 1e9 limbs; each multiply is bounded below uint64 overflow.
    constexpr std::uint64_t base=1000000000;
    std::vector<std::uint32_t> limbs;
    while(coefficient){limbs.push_back(std::uint32_t(coefficient%base));coefficient/=base;}
    auto multiply=[&](std::uint32_t f) {
        std::uint64_t carry=0;
        for(auto& limb:limbs) {
            auto x=std::uint64_t(limb)*f+carry;
            limb=std::uint32_t(x%base);carry=x/base;
        }
        while(carry){limbs.push_back(std::uint32_t(carry%base));carry/=base;}
    };
    if(power>=0) {
        int n=power;
        while(n>=29){multiply(1u<<29);n-=29;}
        if(n)multiply(1u<<n);
    } else {
        int n=-power;
        while(n>=12){multiply(244140625u);n-=12;} // 5^12
        std::uint32_t f=1;while(n--)f*=5;
        if(f!=1)multiply(f);
    }
    std::string digits=std::to_string(limbs.back());
    for(std::size_t i=limbs.size()-1;i--;) {
        auto part=std::to_string(limbs[i]);
        digits.append(9-part.size(),'0');digits+=part;
    }
    if(power>=0)return sign+digits;
    int point=int(digits.size())+power;
    if(style==0 && point<=-6) {
        std::string text=sign+digits.substr(0,1);
        if(digits.size()>1)text+="."+digits.substr(1);
        return text+"E"+std::to_string(point-1);
    }
    if(point<=0)return sign+"0."+std::string(std::size_t(-point),'0')+digits;
    return sign+digits.substr(0,std::size_t(point))+"."+digits.substr(std::size_t(point));
}
}
