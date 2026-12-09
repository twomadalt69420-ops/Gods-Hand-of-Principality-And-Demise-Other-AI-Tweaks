#pragma once
#include <cstddef>
#include <array>
#include <string>
#include <string_view>

namespace ghx {
inline constexpr std::size_t max_block = 8u << 20;
inline constexpr std::size_t max_note = 1u << 20;
// Decode an entire bounded block (codec IDs 0–26 and 30). Throws std::runtime_error
// on malformed or unsupported data. No note multiplicity operations.
std::string decode_block(unsigned codec, std::string_view packed, std::size_t expected);
using ModelBank=std::array<std::array<unsigned,256>,5>;
std::string decode_trained(std::string_view packed,std::size_t expected,const ModelBank& models);
}
