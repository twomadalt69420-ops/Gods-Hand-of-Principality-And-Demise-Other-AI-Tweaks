#pragma once
#include "ghx/codec.hpp"
namespace ghx {
enum class CompressionProfile { fast, balanced, maximum, absolute, v11_absolute, v12_absolute, v13_absolute, v14_absolute, v20_absolute, v21_absolute, v22_absolute, v23_absolute, v25_absolute, v26_absolute };
struct EncodedBlock { unsigned codec; std::string payload; };
// Exact byte encoding of a canonical record stream. Noncanonical JSON
// spellings can fall back to unfiltered byte compression.
EncodedBlock encode_block(std::string_view raw, CompressionProfile profile);
// Force a particular wire codec for conformance and experimentation.
std::string encode_block_as(unsigned codec, std::string_view raw);
}
