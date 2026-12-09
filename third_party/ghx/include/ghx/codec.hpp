#pragma once
#include <cstddef>
#include <string>
#include <string_view>

namespace ghx {
inline constexpr std::size_t max_block = 8u << 20;
inline constexpr std::size_t max_note = 1u << 20;
// Decode an entire bounded block (codec IDs 0–19). Throws std::runtime_error
// on malformed or unsupported data. No note multiplicity operations.
std::string decode_block(unsigned codec, std::string_view packed, std::size_t expected);
}
