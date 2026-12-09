#pragma once
#include "ghx/codec.hpp"
#include <cstdint>
namespace ghx {
enum class CompressionProfile { fast, balanced, maximum, absolute, v11_absolute, v12_absolute, v13_absolute, v14_absolute, v20_absolute, v21_absolute, v22_absolute, v23_absolute, v25_absolute, v26_absolute };
struct EncodedBlock { unsigned codec; std::string payload; };
// Fixed memory histogram of the five exact predictor columns.
using ModelHistogram=std::array<std::array<std::uint64_t,256>,5>;
void collect_models(std::string_view raw,ModelHistogram&);
ModelBank normalize_models(const ModelHistogram&);
// Empty result means no valid bounded filtered candidate.
std::string encode_trained(std::string_view raw,const ModelBank&);
// Exact byte encoding of a canonical record stream. Noncanonical JSON
// spellings can fall back to unfiltered byte compression.
EncodedBlock encode_block(std::string_view raw, CompressionProfile profile);
// Force a particular wire codec for conformance and experimentation.
std::string encode_block_as(unsigned codec, std::string_view raw);
}
