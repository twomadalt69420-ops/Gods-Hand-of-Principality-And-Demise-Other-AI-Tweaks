#pragma once
#include <string_view>
#include <cstdint>
namespace ghx::detail {
inline unsigned lane_context(std::string_view lane,unsigned mask) {
    unsigned h=0;
    for(unsigned char b:lane)h=(31*h+b)&mask;
    return h;
}
inline unsigned combined_context(std::string_view lane,std::string_view tail,
                                 unsigned prior,unsigned mode) {
    std::uint32_t h=2166136261u;
    auto byte=[&](unsigned b){h=(h^b)*16777619u;};
    for(unsigned char b:lane)byte(b);
    if(mode&4){byte(255);for(unsigned char b:tail)byte(b);}
    if(mode&8)byte(prior);
    h^=h>>16;h*=0x85ebca6bu;h^=h>>13;
    return (h^(h>>8)^(h>>24))&255u;
}
}
