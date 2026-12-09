#pragma once
#include <cstddef>
#include <cstdint>
namespace ghx::detail {
inline std::uint32_t raw_dictionary(std::size_t n) {
    std::uint32_t d=4096;
    while(d<n)d*=2; // caller has checked n <= 8 MiB
    return d;
}
}
