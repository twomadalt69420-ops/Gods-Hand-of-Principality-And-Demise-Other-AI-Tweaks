#pragma once
#include "ghx/codec.hpp"
#include <cstdint>
namespace ghx {
enum class CompressionProfile { fast, balanced, maximum, absolute, v11_absolute, v12_absolute, v13_absolute, v14_absolute, v20_absolute, v21_absolute, v22_absolute, v23_absolute, v25_absolute, v26_absolute, v38_absolute };
struct EncodedBlock { unsigned codec; std::string payload; };
// Exact byte encoding of a canonical record stream. Noncanonical JSON
// spellings can fall back to unfiltered byte compression.
EncodedBlock encode_block(std::string_view raw, CompressionProfile profile);
// Force a particular wire codec for conformance and experimentation.
std::string encode_block_as(unsigned codec, std::string_view raw);
using TrainingHistogram=std::array<std::array<std::uint64_t,256>,5>;
// Add the five reversible column streams of one explicit record block.
// Unavailable transforms are skipped, not counted as synthetic notes.
bool accumulate_training(TrainingHistogram&,std::string_view raw);
ModelBank normalize_training(const TrainingHistogram&);
// Compatibility names used by the fork's existing callers.
using ModelHistogram=TrainingHistogram;
inline void collect_models(std::string_view raw,ModelHistogram& hist){(void)accumulate_training(hist,raw);}
inline ModelBank normalize_models(const ModelHistogram& hist){return normalize_training(hist);}
void validate_model_bank(const ModelBank&);
// Empty result means the transform is unavailable or not byte-exact.
std::string encode_trained(std::string_view raw,const ModelBank&);
}
