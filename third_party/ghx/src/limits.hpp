#pragma once
#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <cstdint>
#include <ios>
namespace ghx::limits {
inline std::size_t configured(const char* key,std::size_t fallback,std::size_t maximum) {
    const char* text=std::getenv(key);
    if(!text)return fallback;
    std::string_view value(text);
    std::uint64_t n=0;
    auto r=std::from_chars(value.data(),value.data()+value.size(),n);
    if(value.empty() || value.size()>20 || r.ec!=std::errc{} ||
       r.ptr!=value.data()+value.size() || n==0 || n>maximum)
        throw std::runtime_error(std::string("invalid resource budget: ")+key);
    return static_cast<std::size_t>(n);
}
inline std::size_t manifest_bytes() {
    auto cap=std::min<std::uint64_t>(std::string().max_size()-1,
                                  std::numeric_limits<std::streamsize>::max()-1);
    return configured("GHX_MAX_MANIFEST_BYTES",64u<<20,static_cast<std::size_t>(cap));
}
inline std::size_t manifest_nodes() {
    auto bytes=manifest_bytes();
    auto fallback=bytes<=(64u<<20)?4000000u:std::max<std::size_t>(4000000u,bytes/16);
    return configured("GHX_MAX_MANIFEST_NODES",fallback,std::numeric_limits<std::size_t>::max()-1);
}
}
